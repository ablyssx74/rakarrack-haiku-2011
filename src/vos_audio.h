// V\OS audio engine of the native interface, included at the end of jack.C (it shares that file's buffers and jackprocess()).
//
// V\OS has no BBufferConsumer/BMediaRoster, but its media2 kit can put a filter into PipeWire's graph: one node with two inputs
// and two outputs, linked to the default microphone (or line-in) and the default speakers. The effects allocate their buffers for
// one block size (J_PERIOD) when the engine is built, while the graph chooses its own, so whole blocks are passed through the
// ring buffers. RAKARRACK_FRAMES sets the block size.

#include <atomic>
#include <vector>
#include <media2/MediaConnection.h>
#include <media2/MediaGraph.h>
#include <media2/MediaUnit.h>
#include <ObjectList.h>

static std::atomic<bool> sEngineReady(false);
static std::atomic<uint32> sGraphRate(0);

class RakUnit : public BMediaUnit {
public:
	RakUnit()
		:
		BMediaUnit("Rakarrack", B_MEDIA_FILTER)
	{
		static const char* const kNames[4] = { "in_L", "in_R", "out_L", "out_R" };
		for (int i = 0; i < 2; i++) {
			fIn[i] = new BMediaInput(kNames[i]);
			fIn[i]->SetAcceptedTypes(B_MEDIA_TYPE_BIT(B_MEDIA_RAW_AUDIO));
			RegisterInput(fIn[i]);
			fOut[i] = new BMediaOutput(kNames[2 + i]);
			fOut[i]->SetAcceptedTypes(B_MEDIA_TYPE_BIT(B_MEDIA_RAW_AUDIO));
			RegisterOutput(fOut[i]);
		}
	}

	virtual ~RakUnit()
	{
		Stop();
		for (int i = 0; i < 2; i++) {
			UnregisterInput(fIn[i]);
			UnregisterOutput(fOut[i]);
			delete fIn[i];
			delete fOut[i];
		}
	}

	BMediaInput* In(int i) const { return fIn[i]; }
	BMediaOutput* Out(int i) const { return fOut[i]; }

protected:
	// PipeWire's real-time thread
	virtual void ProcessCycle(uint32 frames) override
	{
		size_t size;
		float* in[2];
		float* out[2];
		for (int i = 0; i < 2; i++) {
			in[i] = (float*)BufferFor(fIn[i], &size);
			out[i] = (float*)BufferFor(fOut[i], &size);
		}
		sGraphRate.store(SampleRate());

		if (!sEngineReady.load() || frames > kMaxCycle) {
			for (int i = 0; i < 2; i++) {
				if (out[i] != NULL)
					memset(out[i], 0, frames * sizeof(float));
			}
			return;
		}

		static const float kSilence[kMaxCycle] = {};
		rbInputLeft->Write((float*)(in[0] != NULL ? in[0] : kSilence), frames);
		rbInputRight->Write((float*)(in[1] != NULL ? in[1] : kSilence), frames);

		const int period = JackOUT->J_PERIOD;
		while (rbInputLeft->Available() >= period && rbOutputLeft->FreeSpace() >= period) {
			jackprocess(period, NULL);
			rbOutputLeft->Write(JackOUT->efxoutl, period);
			rbOutputRight->Write(JackOUT->efxoutr, period);
		}

		// Short only while the first block fills up, when the graph's cycle is not a multiple of the block.
		const bool enough = rbOutputLeft->Available() >= (int)frames;
		for (int i = 0; i < 2; i++) {
			SimpleRingBuffer* ring = i == 0 ? rbOutputLeft : rbOutputRight;
			float* target = out[i] != NULL ? out[i] : fScratch;
			if (enough)
				ring->Read(target, frames);
			else
				memset(target, 0, frames * sizeof(float));
		}
	}

private:
	static const uint32 kMaxCycle = 8192;
	BMediaInput* fIn[2];
	BMediaOutput* fOut[2];
	float fScratch[kMaxCycle];
};

static RakUnit* sUnit = NULL;

// the links made to the devices, to be taken down again before the node goes
struct RakLink {
	BMediaGraph::ForeignPort port;
	int side, channel;	// side 0: from a capture port, 1: to a playback port
};
static std::vector<RakLink> sLinks;

// Links the unit's two ports to the first two ports of the default device; a mono microphone feeds both sides.
static void
LinkToDefaultDevices()
{
	BMediaGraph* graph = BMediaGraph::Instance();
	if (graph == NULL)
		return;

	// PipeWire registers the new node's ports a moment after Start(): wait for all four.
	for (int tries = 0; tries < 200; tries++) {
		int ready = 0;
		uint32 port;
		for (int i = 0; i < 2; i++) {
			if (graph->GetConnectionPortIds(sUnit->In(i), &port, 1) > 0 && port != 0)
				ready++;
			if (graph->GetConnectionPortIds(sUnit->Out(i), &port, 1) > 0 && port != 0)
				ready++;
		}
		if (ready == 4)
			break;
		snooze(10000);
	}

	for (int side = 0; side < 2; side++) {	// 0: capture, 1: playback
		media_client_id device = 0;
		status_t status = side == 0 ? graph->GetDefaultAudioInput(&device) : graph->GetDefaultAudioOutput(&device);
		if (status != B_OK) {
			fprintf(stderr, "[Rakarrack] No default audio %s.\n", side == 0 ? "input" : "output");
			continue;
		}

		BObjectList<BMediaGraph::ForeignPort, true> all(8);
		graph->GetForeignPorts((uint32)device, &all);
		const char* wanted = side == 0 ? "out" : "in";
		BMediaGraph::ForeignPort* ports[2] = { NULL, NULL };
		for (int32 i = 0; i < all.CountItems(); i++) {
			BMediaGraph::ForeignPort* port = all.ItemAt(i);
			// a playback device's monitor ports are "out" ports, so they are not picked for playback
			if (port->direction != wanted)
				continue;
			if (port->channel == "FR" || (ports[0] != NULL && ports[1] == NULL))
				ports[1] = port;
			else if (ports[0] == NULL)
				ports[0] = port;
		}
		if (ports[0] == NULL)
			ports[0] = ports[1];
		if (ports[1] == NULL)
			ports[1] = ports[0];
		if (ports[0] == NULL)
			continue;

		for (int i = 0; i < 2; i++) {
			status = side == 0 ? graph->Connect(ports[i], sUnit->In(i)) : graph->Connect(sUnit->Out(i), ports[i]);
			if (status == B_OK)
				sLinks.push_back(RakLink{ *ports[i], side, i });
			else {
				fprintf(stderr, "[Rakarrack] Could not connect to %s: %s\n", ports[i]->name.String(), strerror(status));
			}
		}
	}
}

// Before the engine is built: every effect takes the sample rate and the block size at construction.
void
HaikuDetectAudioSettingsEarly()
{
	int frames = 256;
	const char* wanted = getenv("RAKARRACK_FRAMES");
	if (wanted != NULL && atoi(wanted) >= 64 && atoi(wanted) <= 4096)
		frames = atoi(wanted);

	char latency[32];
	snprintf(latency, sizeof(latency), "%d/48000", frames);
	setenv("PIPEWIRE_LATENCY", latency, 0);

	sUnit = new RakUnit();
	status_t status = sUnit->Start();
	if (status == B_OK) {
		LinkToDefaultDevices();
		for (int i = 0; i < 100 && sGraphRate.load() == 0; i++)
			snooze(10000);
	} else
		fprintf(stderr, "[Rakarrack] No audio: %s (is PipeWire running?)\n", strerror(status));

	g_HaikuDetectedRate = sGraphRate.load() != 0 ? sGraphRate.load() : 48000;
	g_HaikuDetectedFrames = frames;
}

int
JACKstart(RKR* rkr_, jack_client_t* jackclient_)
{
	JackOUT = rkr_;
	pthread_mutex_init(&jmutex, NULL);

	const uint32_t size = g_HaikuDetectedRate * 2;
	rbInputLeft = new SimpleRingBuffer(size);
	rbInputRight = new SimpleRingBuffer(size);
	rbOutputLeft = new SimpleRingBuffer(size);
	rbOutputRight = new SimpleRingBuffer(size);

	printf("[Rakarrack] Audio engine started: %u Hz, %d frames.\n", g_HaikuDetectedRate, g_HaikuDetectedFrames);
	sEngineReady.store(true);
	return B_OK;
}

extern "C" void
HaikuAudioShutdown()
{
	sEngineReady.store(false);
	// V's media kit crashes (in PipeWireBackend::_ForeignLinkRemoved) if the node goes while links of it remain
	BMediaGraph* graph = BMediaGraph::Instance();
	if (graph != NULL && sUnit != NULL) {
		for (const RakLink& link : sLinks) {
			if (link.side == 0)
				graph->Disconnect(&link.port, sUnit->In(link.channel));
			else
				graph->Disconnect(sUnit->Out(link.channel), &link.port);
		}
		sLinks.clear();
	}
	delete sUnit;
	sUnit = NULL;
	if (rk != NULL)
		rk->MidiShutdown();
}
