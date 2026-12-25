// V\OS MIDI through the ALSA sequencer, as Linux programs do it. V's midi2 kit is not used: its ports take "8 bit raw
// midi" only, and PipeWire refuses to link the 32 bit UMP ports of MIDI hardware to them.
// Built without -I. so that this file alone gets the real ALSA header.
#include <alsa/asoundlib.h>

#include <atomic>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>

#include "vos_midi.h"

static snd_seq_t* sSeq = NULL;
static snd_midi_event_t* sDecoder = NULL;
static snd_midi_event_t* sEncoder = NULL;
static int sIn = -1, sOut = -1, sWatch = -1;
static pthread_t sThread;
static std::atomic<bool> sQuit(false);
static pthread_mutex_t sSendLock = PTHREAD_MUTEX_INITIALIZER;
static VosMidiHandler sHandler = NULL;
static void* sCookie = NULL;


// connects a port to our input if it is MIDI hardware that can be read
static void
ConnectIfHardware(int client, int port)
{
	snd_seq_port_info_t* info;
	snd_seq_port_info_alloca(&info);
	if (client == snd_seq_client_id(sSeq) || snd_seq_get_any_port_info(sSeq, client, port, info) < 0)
		return;

	const unsigned int readable = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
	unsigned int caps = snd_seq_port_info_get_capability(info);
	if ((caps & readable) != readable || (caps & SND_SEQ_PORT_CAP_NO_EXPORT) != 0
		|| (snd_seq_port_info_get_type(info) & SND_SEQ_PORT_TYPE_HARDWARE) == 0)
		return;

	if (snd_seq_connect_from(sSeq, sIn, client, port) == 0)
		printf("[Rakarrack] MIDI input connected: %s\n", snd_seq_port_info_get_name(info));
}


static void
ConnectAllHardware()
{
	snd_seq_client_info_t* client;
	snd_seq_port_info_t* port;
	snd_seq_client_info_alloca(&client);
	snd_seq_port_info_alloca(&port);

	snd_seq_client_info_set_client(client, -1);
	while (snd_seq_query_next_client(sSeq, client) == 0) {
		int id = snd_seq_client_info_get_client(client);
		snd_seq_port_info_set_client(port, id);
		snd_seq_port_info_set_port(port, -1);
		while (snd_seq_query_next_port(sSeq, port) == 0)
			ConnectIfHardware(id, snd_seq_port_info_get_port(port));
	}
}


static void*
ReadThread(void*)
{
	int count = snd_seq_poll_descriptors_count(sSeq, POLLIN);
	struct pollfd* fds = (struct pollfd*)alloca(count * sizeof(struct pollfd));
	snd_seq_poll_descriptors(sSeq, fds, count, POLLIN);

	while (!sQuit) {
		if (poll(fds, count, 200) <= 0)
			continue;

		snd_seq_event_t* event = NULL;
		while (!sQuit && snd_seq_event_input(sSeq, &event) >= 0 && event != NULL) {
			if (event->dest.port == sWatch) {
				if (event->type == SND_SEQ_EVENT_PORT_START)
					ConnectIfHardware(event->data.addr.client, event->data.addr.port);
				continue;
			}

			unsigned char data[256];
			long length = snd_midi_event_decode(sDecoder, data, sizeof(data), event);
			if (length > 0)
				sHandler(sCookie, data, length);
		}
	}
	return NULL;
}


static void
Close()
{
	if (sDecoder != NULL)
		snd_midi_event_free(sDecoder);
	if (sEncoder != NULL)
		snd_midi_event_free(sEncoder);
	if (sSeq != NULL)
		snd_seq_close(sSeq);
	sDecoder = sEncoder = NULL;
	sSeq = NULL;
}


bool
VosMidiStart(VosMidiHandler handler, void* cookie)
{
	if (sSeq != NULL)
		return true;

	if (snd_seq_open(&sSeq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) {
		sSeq = NULL;
		fprintf(stderr, "[Rakarrack] No ALSA sequencer: MIDI is off\n");
		return false;
	}
	snd_seq_set_client_name(sSeq, "Rakarrack");

	const unsigned int type = SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION;
	sIn = snd_seq_create_simple_port(sSeq, "Rakarrack IN",
		SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE, type);
	sOut = snd_seq_create_simple_port(sSeq, "Rakarrack OUT",
		SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ, type);
	// a private port that hears of new ones
	sWatch = snd_seq_create_simple_port(sSeq, "watch",
		SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_NO_EXPORT, SND_SEQ_PORT_TYPE_APPLICATION);

	if (sIn < 0 || sOut < 0 || sWatch < 0 || snd_midi_event_new(256, &sDecoder) < 0
		|| snd_midi_event_new(256, &sEncoder) < 0) {
		Close();
		return false;
	}
	snd_midi_event_no_status(sDecoder, 1);	// every message carries its status byte

	snd_seq_connect_from(sSeq, sWatch, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
	ConnectAllHardware();

	sHandler = handler;
	sCookie = cookie;
	sQuit = false;
	if (pthread_create(&sThread, NULL, ReadThread, NULL) != 0) {
		Close();
		return false;
	}
	return true;
}


void
VosMidiSend(const unsigned char* data, size_t length)
{
	pthread_mutex_lock(&sSendLock);
	if (sSeq != NULL) {
		snd_seq_event_t event;
		snd_seq_ev_clear(&event);
		snd_midi_event_reset_encode(sEncoder);
		if (snd_midi_event_encode(sEncoder, data, length, &event) > 0 && event.type != SND_SEQ_EVENT_NONE) {
			snd_seq_ev_set_source(&event, sOut);
			snd_seq_ev_set_subs(&event);
			snd_seq_ev_set_direct(&event);
			snd_seq_event_output_direct(sSeq, &event);
		}
	}
	pthread_mutex_unlock(&sSendLock);
}


void
VosMidiStop()
{
	if (sSeq == NULL)
		return;

	sQuit = true;
	pthread_join(sThread, NULL);

	pthread_mutex_lock(&sSendLock);
	Close();
	pthread_mutex_unlock(&sSendLock);
}
