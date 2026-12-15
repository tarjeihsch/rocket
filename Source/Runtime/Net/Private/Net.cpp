#include <Net.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#endif

#include <CVar.h>
#include <Log.h>
#include <Module.h>
#include <Stats.h>

#include "NetSimulator.h"

DECLARE_STAT_GROUP(Net, "Net");

#if !defined(RK_DIST)
// Added to every datagram an endpoint sends, so a round trip between two endpoints that both
// simulate takes twice the latency.
static CVar<float> CVarSimLatency("net_sim_latency_ms", 0.0f, { 0.0f, 5000.0f });
// Up to this much more or less than the latency, which reorders datagrams.
static CVar<float> CVarSimJitter("net_sim_jitter_ms", 0.0f, { 0.0f, 5000.0f });
static CVar<float> CVarSimLoss("net_sim_loss", 0.0f, { 0.0f, 1.0f });
static CVar<float> CVarSimDuplicate("net_sim_duplicate", 0.0f, { 0.0f, 1.0f });
#endif

NetSimSettings Net::GetSimSettings()
{
#if !defined(RK_DIST)
    return { CVarSimLatency.Get(), CVarSimJitter.Get(), CVarSimLoss.Get(), CVarSimDuplicate.Get() };
#else
    return {};
#endif
}

class NetModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
#if defined(_WIN32)
        WSADATA data;
        const int result = WSAStartup(MAKEWORD(2, 2), &data);

        if (result != 0)
        {
            Log::Error("[Net] WSAStartup failed with %d\n", result);
        }

        started = result == 0;
#endif
    }

    void Shutdown() override
    {
#if defined(_WIN32)
        if (started)
        {
            WSACleanup();
            started = false;
        }
#endif
    }

private:
    bool started = false;
};

DECLARE_MODULE(NetModule);
