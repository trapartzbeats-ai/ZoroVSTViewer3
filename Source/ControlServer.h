#pragma once

// Zoro VST Viewer - optional local control port (v2.6).
// Newline-delimited JSON over 127.0.0.1 TCP. Off unless started with --control[=port].
// Request : {"cmd":"state","args":{...}}\n      Reply: {"ok":true,"result":...}\n  or {"ok":false,"error":"..."}\n
// Handlers run on the JUCE message thread, so they may touch UI freely.

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <atomic>
#include <functional>

namespace zoro
{
class ControlServer final : private juce::Thread
{
public:
    using Handler = std::function<juce::var(const juce::String& cmd, const juce::var& args, juce::String& error)>;

    ControlServer(int portNumber, Handler h) : juce::Thread("Viewer control server"), port(portNumber), handler(std::move(h)) {}
    ~ControlServer() override { signalThreadShouldExit(); listener.close(); stopThread(3000); }

    bool start()
    {
        if (! listener.createListener(port, "127.0.0.1")) return false;
        startThread();
        return true;
    }
    int getPort() const { return port; }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            std::unique_ptr<juce::StreamingSocket> c(listener.waitForNextConnection());
            if (c == nullptr) { wait(50); continue; }
            serve(*c);
        }
    }

    void serve(juce::StreamingSocket& c)
    {
        juce::String pending;
        char buf[4096];
        while (! threadShouldExit() && c.isConnected())
        {
            if (c.waitUntilReady(true, 200) != 1) continue;
            const int n = c.read(buf, sizeof(buf), false);
            if (n <= 0) break;
            pending += juce::String::fromUTF8(buf, n);
            int nl;
            while ((nl = pending.indexOfChar('\n')) >= 0)
            {
                const auto line = pending.substring(0, nl).trim(); pending = pending.substring(nl + 1);
                if (line.isEmpty()) continue;
                const auto reply = process(line) + "\n";
                c.write(reply.toRawUTF8(), static_cast<int>(reply.getNumBytesAsUTF8()));
            }
            if (pending.length() > (1 << 20)) break;
        }
    }

    juce::String process(const juce::String& line)
    {
        juce::var req;
        if (juce::JSON::parse(line, req).failed() || ! req.isObject())
            return reply(false, {}, "invalid JSON request");
        const auto cmd = req["cmd"].toString();
        const auto args = req.hasProperty("args") ? req["args"] : juce::var(new juce::DynamicObject());

        struct Shared { juce::var result; juce::String error; juce::WaitableEvent done; };
        auto sh = std::make_shared<Shared>();
        juce::MessageManager::callAsync([this, cmd, args, sh]
        {
            try { sh->result = handler(cmd, args, sh->error); } catch (...) { sh->error = "handler threw"; }
            sh->done.signal();
        });
        if (! sh->done.wait(30000)) return reply(false, {}, "timed out waiting for the UI thread");
        return sh->error.isNotEmpty() ? reply(false, {}, sh->error) : reply(true, sh->result, {});
    }

    static juce::String reply(bool ok, const juce::var& result, const juce::String& err)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty("ok", ok);
        if (ok) o->setProperty("result", result); else o->setProperty("error", err);
        return juce::JSON::toString(juce::var(o), true);
    }

    int port;
    Handler handler;
    juce::StreamingSocket listener;
};
} // namespace zoro
