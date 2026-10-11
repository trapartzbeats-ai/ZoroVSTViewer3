#pragma once

// Zoro VST Viewer - region screen recorder (v2.5).
//
// Records just a window/region (not the whole screen) with audio, using the
// Tempo stack:  tempo-capture (DXGI, --region)  ->  pipe  ->  tempo-encode --stream
// The audio the plugin produces is tapped from the host output and written as a
// s16le side file that tempo-encode muxes in when the recording is finalised.

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <atomic>
#include <memory>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace zoro
{
struct RecorderPaths
{
    juce::File capture, encode;
    bool valid() const { return capture.existsAsFile() && encode.existsAsFile(); }
};

// Looks for the Tempo binaries: TEMPO_DIR env, saved path, then common locations.
inline RecorderPaths findTempoBinaries(const juce::String& override = {})
{
    juce::StringArray roots;
    if (override.isNotEmpty()) roots.add(override);
    const auto env = juce::SystemStats::getEnvironmentVariable("TEMPO_DIR", {});
    if (env.isNotEmpty()) roots.add(env);
    roots.add("D:\\Projects\\Tempo");
    roots.add(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getFullPathName());

    for (auto& r : roots)
    {
        const juce::File root(r);
        for (auto sub : { "target\\release", "bin", "" })
        {
            const auto dir = juce::String(sub).isEmpty() ? root : root.getChildFile(sub);
            RecorderPaths p { dir.getChildFile("tempo-capture.exe"), dir.getChildFile("tempo-encode.exe") };
            if (p.valid()) return p;
        }
    }
    return {};
}

// Writes planar float audio from the audio thread to a raw s16le stereo file.
class PcmSideWriter final : private juce::Thread
{
public:
    PcmSideWriter() : juce::Thread("Viewer PCM writer"), fifo(1 << 18), buf(1 << 18, 2) {}
    ~PcmSideWriter() override { close(); }

    bool open(const juce::File& f)
    {
        close();
        f.deleteFile();
        stream = std::make_unique<juce::FileOutputStream>(f);
        if (! stream->openedOk()) { stream.reset(); return false; }
        dropped = 0;
        startThread();
        return true;
    }

    void close()
    {
        if (isThreadRunning()) { signalThreadShouldExit(); stopThread(2000); }
        drain();
        if (stream) { stream->flush(); stream.reset(); }
    }

    // audio thread
    void push(const juce::AudioBuffer<float>& b, int n)
    {
        if (! stream) return;
        int s1, n1, s2, n2;
        fifo.prepareToWrite(n, s1, n1, s2, n2);
        if (n1 + n2 < n) { ++dropped; fifo.finishedWrite(0); return; }
        for (int c = 0; c < 2; ++c)
        {
            const float* src = b.getReadPointer(juce::jmin(c, b.getNumChannels() - 1));
            if (n1 > 0) buf.copyFrom(c, s1, src, n1);
            if (n2 > 0) buf.copyFrom(c, s2, src + n1, n2);
        }
        fifo.finishedWrite(n1 + n2);
    }

    int droppedBlocks() const { return dropped.load(); }

private:
    void run() override
    {
        while (! threadShouldExit()) { drain(); wait(15); }
    }

    void drain()
    {
        if (! stream) return;
        int s1, n1, s2, n2;
        const int ready = fifo.getNumReady();
        if (ready <= 0) return;
        fifo.prepareToRead(ready, s1, n1, s2, n2);
        auto write = [this](int start, int count)
        {
            tmp.resize(static_cast<size_t>(count) * 2);
            for (int i = 0; i < count; ++i)
                for (int c = 0; c < 2; ++c)
                {
                    const float v = juce::jlimit(-1.0f, 1.0f, buf.getSample(c, start + i));
                    tmp[static_cast<size_t>(i) * 2 + static_cast<size_t>(c)] = static_cast<juce::int16>(std::lround(v * 32767.0f));
                }
            stream->write(tmp.data(), tmp.size() * sizeof(juce::int16));
        };
        if (n1 > 0) write(s1, n1);
        if (n2 > 0) write(s2, n2);
        fifo.finishedRead(n1 + n2);
    }

    juce::AbstractFifo fifo;
    juce::AudioBuffer<float> buf;
    std::unique_ptr<juce::FileOutputStream> stream;
    std::vector<juce::int16> tmp;
    std::atomic<int> dropped { 0 };
};

class ScreenRecorder
{
public:
    ~ScreenRecorder() { stop(); }

    bool isRecording() const { return recording; }
    juce::File getOutput() const { return outFile; }
    juce::String getStatus() const { return status; }

    // `screenBounds` is in JUCE logical screen coordinates.
    bool start(juce::Rectangle<int> screenBounds, const juce::File& mp4, double sampleRate,
               int fps, const RecorderPaths& paths, juce::String& error)
    {
#if JUCE_WINDOWS
        if (recording) return true;
        if (! paths.valid()) { error = "tempo-capture.exe / tempo-encode.exe not found (set TEMPO_DIR)"; return false; }

        // Map to the monitor that contains the region and convert to physical pixels.
        const auto& displays = juce::Desktop::getInstance().getDisplays();
        const auto centre = screenBounds.getCentre();
        const auto* disp = displays.getDisplayForPoint(centre);
        if (disp == nullptr) { error = "Cannot find the display for the recording region"; return false; }
        int monitorIndex = 0;
        for (int i = 0; i < displays.displays.size(); ++i)
            if (&displays.displays.getReference(i) == disp) monitorIndex = i;
        // keep the primary display at index 0, as DXGI enumerates it first
        if (! disp->isMain && monitorIndex == 0) monitorIndex = 1;
        if (disp->isMain) monitorIndex = 0;

        const auto physRegion = displays.logicalToPhysical(screenBounds);
        const auto physDisp = displays.logicalToPhysical(disp->totalArea);
        auto rel = physRegion.getIntersection(physDisp).translated(-physDisp.getX(), -physDisp.getY());
        const int w = rel.getWidth() & ~1, h = rel.getHeight() & ~1;
        if (w < 64 || h < 64) { error = "Recording region is too small or off-screen"; return false; }

        outFile = mp4; outFile.getParentDirectory().createDirectory(); outFile.deleteFile();
        pcmFile = outFile.withFileExtension("pcm");
        logFile = outFile.withFileExtension("recorder.log");
        if (! pcm.open(pcmFile)) { error = "Cannot create audio side file"; return false; }

        const auto capCmd = "\"" + paths.capture.getFullPathName() + "\" --fps " + juce::String(fps)
                          + " --monitor " + juce::String(monitorIndex)
                          + " --region " + juce::String(rel.getX()) + "," + juce::String(rel.getY())
                          + "," + juce::String(w) + "," + juce::String(h);
        const auto encCmd = "\"" + paths.encode.getFullPathName() + "\" --stream --width " + juce::String(w)
                          + " --height " + juce::String(h) + " --fps " + juce::String(fps)
                          + " --audio-file \"" + pcmFile.getFullPathName() + "\" --audio-sr "
                          + juce::String(static_cast<int>(sampleRate)) + " --audio-ch 2 --out \""
                          + outFile.getFullPathName() + "\"";

        SECURITY_ATTRIBUTES sa { sizeof(sa), nullptr, TRUE };
        HANDLE pipeRead = nullptr, pipeWrite = nullptr;
        if (! CreatePipe(&pipeRead, &pipeWrite, &sa, 1 << 22)) { error = "CreatePipe failed"; pcm.close(); return false; }
        SetHandleInformation(pipeRead, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        SetHandleInformation(pipeWrite, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

        HANDLE logH = CreateFileW(logFile.getFullPathName().toWideCharPointer(), FILE_APPEND_DATA | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        HANDLE nulIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

        auto spawn = [&](const juce::String& cmd, HANDLE in, HANDLE out, PROCESS_INFORMATION& pi) -> bool
        {
            STARTUPINFOW si {}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdInput = in; si.hStdOutput = out; si.hStdError = logH;
            std::wstring mutableCmd(cmd.toWideCharPointer());
            return CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                  nullptr, nullptr, &si, &pi) != 0;
        };

        PROCESS_INFORMATION encPi {}, capPi {};
        bool ok = spawn(encCmd, pipeRead, logH, encPi);
        if (ok) ok = spawn(capCmd, nulIn, pipeWrite, capPi);

        CloseHandle(pipeRead); CloseHandle(pipeWrite);
        if (logH != INVALID_HANDLE_VALUE) CloseHandle(logH);
        if (nulIn != INVALID_HANDLE_VALUE) CloseHandle(nulIn);

        if (! ok)
        {
            if (encPi.hProcess) { TerminateProcess(encPi.hProcess, 1); CloseHandle(encPi.hProcess); CloseHandle(encPi.hThread); }
            pcm.close();
            error = "Could not launch the Tempo recorder (see " + logFile.getFileName() + ")";
            return false;
        }

        captureProc = capPi.hProcess; CloseHandle(capPi.hThread);
        encodeProc = encPi.hProcess;  CloseHandle(encPi.hThread);
        recording = true; startMs = juce::Time::getMillisecondCounter();
        status = "Recording " + juce::String(w) + "x" + juce::String(h) + " @ " + juce::String(fps) + " fps";
        return true;
#else
        juce::ignoreUnused(screenBounds, mp4, sampleRate, fps, paths);
        error = "The Tempo screen recorder is only available on Windows";
        return false;
#endif
    }

    // Stops capture, lets the encoder finalise the MP4 (up to ~60 s).
    bool stop()
    {
#if JUCE_WINDOWS
        if (! recording) return false;
        recording = false;
        pcm.close();
        if (captureProc) { TerminateProcess(static_cast<HANDLE>(captureProc), 0); CloseHandle(static_cast<HANDLE>(captureProc)); captureProc = nullptr; }
        bool finished = true;
        if (encodeProc)
        {
            finished = WaitForSingleObject(static_cast<HANDLE>(encodeProc), 60000) == WAIT_OBJECT_0;
            if (! finished) TerminateProcess(static_cast<HANDLE>(encodeProc), 1);
            CloseHandle(static_cast<HANDLE>(encodeProc)); encodeProc = nullptr;
        }
        pcmFile.deleteFile();
        const bool ok = finished && outFile.existsAsFile() && outFile.getSize() > 1024;
        status = ok ? "Saved " + outFile.getFileName() : "Recording failed - see " + logFile.getFileName();
        return ok;
#else
        return false;
#endif
    }

    double elapsedSeconds() const { return recording ? (juce::Time::getMillisecondCounter() - startMs) / 1000.0 : 0.0; }
    void pushAudio(const juce::AudioBuffer<float>& b, int n) { if (recording) pcm.push(b, n); }

private:
    bool recording = false;
    juce::File outFile, pcmFile, logFile;
    juce::String status;
    juce::uint32 startMs = 0;
    PcmSideWriter pcm;
    void* captureProc = nullptr;
    void* encodeProc = nullptr;
};

} // namespace zoro
