/*
    REEV-R as module.wasm: the original's processor, wrapped by the kit's plugin.cpp. REEVR_HEADLESS leaves out the editor, which is
    ui.wasm (editor.cpp). sync.h has what the two exchange beside parameters and state.

    Where the host refuses threads, impulse responses are loaded in runMainThread().
*/

#include <wclap_juce/plugin.h>

#include <clap/plugin-features.h>

#include "sync.h"

#include <optional>

namespace
{
using namespace reevr_sync;

struct Page final : wclap_juce::PageExtension
{
    void receive (juce::AudioProcessor& processor, std::uint8_t type, const void* payload, std::size_t size) override
    {
        auto& p = static_cast<REEVRAudioProcessor&> (processor);
        juce::MemoryInputStream in (payload, size, false);

        switch (type)
        {
            case Frame::patterns: receivePatterns (p, in); break;

            case Frame::settings:
            {
                const auto dualTension = p.dualTension;
                setSettings (p, readValues (payload, size));
                if (p.dualTension != dualTension)
                    p.onTensionChange();
                p.refresh();
                pageEditedState = true;
                break;
            }

            case Frame::view:
                lastView = readValues (payload, size);
                setView (p, lastView);
                break;

            case Frame::sequencer:
            {
                auto& s = *p.sequencer;
                const auto isOpen = in.readBool();
                s.isOpen = false; // the audio thread closes an open one when it changes the pattern
                s.patternIdx = in.readInt();
                s.backup = readPoints (in);
                s.cells.clear();
                for (Cell cell; in.getNumBytesRemaining() >= (juce::int64) sizeof (cell);)
                {
                    in.read (&cell, sizeof (cell));
                    s.cells.push_back (cell);
                }
                s.isOpen = isOpen;
                pageEditedState = true;
                break;
            }

            case Frame::queuePattern:
            {
                const auto serial = in.readInt(), pattern = in.readInt();
                const auto blocks = numBlocks.load (std::memory_order_relaxed);
                if (serial == queueSerial) // a while later, without an answer
                {
                    if (blocks == requestBlocks)
                        changePattern (p);
                    break;
                }
                queueSerial = serial;
                requestBlocks = blocks;
                if (pattern >= 1 && pattern <= 12 && pattern != (p.queuedPattern != 0 ? p.queuedPattern : p.pattern->index + 1))
                {
                    p.queuePattern (pattern);
                    pageEditedState = true;
                }
                break;
            }

            case Frame::impulse: receiveImpulse (p, in); break;
            default: break;
        }
    }

    void receivePatterns (REEVRAudioProcessor& p, juce::MemoryInputStream& in)
    {
        pageSerial = in.readInt();
        const auto moved = in.readInt();

        for (size_t i = 0; i < known.size(); ++i) // the page has ignored what was sent before it had said this
            if (std::exchange (sent[i], false))
                known[i].reset();

        if ((moved & reverbMoved) != 0)
            p.reverbDirty = true; // first: the audio thread must not take the new amount for a turn of the knob
        if ((moved & sendMoved) != 0)
            p.sendDirty = true;

        readPatterns (in, [&] (int i, const PatternContent& content)
        {
            known[(size_t) i] = content;
            patternAt (p, i)->setContent (content);
            pageEditedState = true;
        });

        const auto setAmount = [&p] (const char* id, double average)
        {
            auto* parameter = p.params.getParameter (id);
            if (parameter->getValue() != (float) average)
                parameter->setValueNotifyingHost ((float) average);
        };
        if ((moved & reverbMoved) != 0)
            setAmount ("reverb", p.pattern->getavgY());
        if ((moved & sendMoved) != 0)
            setAmount ("send", p.sendpattern->getavgY());
        if (moved != 0)
            p.refresh();
    }

    void receiveImpulse (REEVRAudioProcessor& p, juce::MemoryInputStream& in)
    {
        const auto number = in.readInt(), total = in.readInt(), position = in.readInt(), pair = in.readInt();
        const auto path = in.readString();
        if (total < 0 || total > (int) maxImpulse)
            return;

        if (total == 0)
        {
            incoming.reset();
            p.loadImpulse ({});
            pageEditedState = true;
            return;
        }
        if (position == 0)
        {
            incoming = std::make_shared<Impulse::Embedded>();
            incoming->path = path;
            incoming->pair = pair;
            incoming->data.setSize ((size_t) total);
            incomingNumber = number;
        }
        const auto length = (int) in.getNumBytesRemaining();
        if (incoming == nullptr || number != incomingNumber || position < 0 || position + length > (int) incoming->data.getSize())
            return;

        in.read (juce::addBytesToPointer (incoming->data.getData(), position), length);
        if (position + length == (int) incoming->data.getSize())
        {
            p.loadImpulse (path, std::exchange (incoming, nullptr));
            pageEditedState = true;
        }
    }

    void opened() override
    {
        pageSerial = queueSerial = 0;
        sendAll = true;
        lastDisplay.reset();
        // A page that went away with the sequencer open left its pattern unapplied. The new one opens it again
        if (processor != nullptr && processor->sequencer->isOpen)
            processor->sequencer->close();
    }

    void runMainThread (juce::AudioProcessor& audioProcessor) override
    {
        processor = &static_cast<REEVRAudioProcessor&> (audioProcessor);
        if (processor->hasPendingImpulse() && ! processor->convolver->hasThreads())
            processor->loadPendingImpulse();
    }

    bool needsMainThread (juce::AudioProcessor& audioProcessor) const noexcept override
    {
        numBlocks.fetch_add (1, std::memory_order_relaxed);
        auto& p = static_cast<REEVRAudioProcessor&> (audioProcessor);
        return p.hasPendingImpulse() && ! hasThreads (p);
    }

    /** The audio thread swaps the convolvers, both have threads or none. */
    static bool hasThreads (REEVRAudioProcessor& p) noexcept { return p.convolver->hasThreads(); }

    void update (juce::AudioProcessor& audioProcessor, const Sender& send) override
    {
        auto& p = static_cast<REEVRAudioProcessor&> (audioProcessor);
        changePatternWithoutAudio (p);

        if (std::exchange (sendAll, false))
        {
            for (auto& k : known)
                k.reset();
            if (! lastView.empty())
                send (Frame::view, lastView.data(), lastView.size() * sizeof (juce::int32));
        }

        juce::MemoryOutputStream out;
        out.writeInt (pageSerial);
        out.writeInt (0);
        const auto empty = out.getDataSize();
        for (int i = 0; i < numPatterns; ++i)
        {
            auto content = patternAt (p, i)->getContent();
            if (known[(size_t) i] == content)
                continue;
            writePattern (out, i, content);
            known[(size_t) i] = std::move (content);
            sent[(size_t) i] = true;
        }
        if (out.getDataSize() > empty)
            send (Frame::patterns, out.getData(), out.getDataSize());

        sendDisplay (p, send);
    }

    /** The audio thread changes the pattern. A host that has stopped calling it would leave the editor waiting. */
    void changePatternWithoutAudio (REEVRAudioProcessor& p)
    {
        const auto now = juce::Time::getMillisecondCounter();
        const auto blocks = numBlocks.load (std::memory_order_relaxed);
        if (blocks != lastBlocks || p.queuedPattern == 0)
        {
            lastBlocks = blocks;
            lastBlockTime = now;
        }
        else if (now - lastBlockTime > 300)
        {
            changePattern (p);
        }
    }

    /** Only while the audio stands still: a block that comes meanwhile would be silent. */
    static void changePattern (REEVRAudioProcessor& p)
    {
        const juce::ScopedLock lock (p.getCallbackLock());
        if (p.queuedPattern != 0)
            p.applyQueuedPattern();
    }

    void sendDisplay (REEVRAudioProcessor& p, const Sender& send)
    {
        Display d {};
        d.xenv = p.xenv;
        d.yenv = p.yenv;
        d.beatsPerSecond = p.beatsPerSecond;
        d.secondsPerBar = p.secondsPerBar;
        d.secondsPerBeat = p.secondsPerBeat;
        d.srate = p.srate;
        d.queuedPattern = p.queuedPattern;
        d.pattern = p.pattern->index;
        d.queueSerial = queueSerial;
        d.blocks = d.queuedPattern != 0 ? (juce::int32) numBlocks.load (std::memory_order_relaxed) : 0;
        d.latency = p.getLatencySamples();
        d.monpos = p.monpos;
        d.drawSeek = p.drawSeek;
        d.playing = p.playing;
        d.waveWidth = p.viewW + 1;
        d.monitorWidth = p.monW + 1;
        d.arrays = Display::waves | (p.ltrigger == Trigger::Audio ? Display::monitor : 0);
        if (p.eqtab > 0 && p.eqFFTReady.exchange (false))
            d.arrays |= Display::eq;
        if (p.showBandsEditor && p.bandsFFTReady.exchange (false))
            d.arrays |= Display::bands;

        juce::MemoryOutputStream out;
        out.write (&d, sizeof (d));
        const auto writeLast = [&out] (const auto& ring, size_t end)
        {
            for (size_t i = 0; i < (size_t) fftSamples; ++i)
                out.writeFloat (ring[(end + ring.size() - (size_t) fftSamples + i) % ring.size()]);
        };
        if ((d.arrays & Display::waves) != 0)
        {
            out.write (p.preSamples.data(), (size_t) d.waveWidth * sizeof (float));
            out.write (p.postSamples.data(), (size_t) d.waveWidth * sizeof (float));
        }
        if ((d.arrays & Display::monitor) != 0)
            out.write (p.monSamples.data(), (size_t) d.monitorWidth * sizeof (float));
        if ((d.arrays & Display::eq) != 0)
            writeLast (p.eqBuffer, p.eqWriteIndex);
        if ((d.arrays & Display::bands) != 0)
            writeLast (p.bandsFFTBuffer, p.bandsFFTWriteIndex);

        if (out.getMemoryBlock() == lastDisplay) // nothing moves while the host is silent
            return;
        lastDisplay = out.getMemoryBlock();
        send (Frame::display, out.getData(), out.getDataSize());
    }

    REEVRAudioProcessor* processor = nullptr;
    std::array<std::optional<PatternContent>, numPatterns> known; // what the page has
    std::array<bool, numPatterns> sent {};                        // since it last said something
    Values lastView;
    std::shared_ptr<Impulse::Embedded> incoming;
    juce::MemoryBlock lastDisplay;
    int incomingNumber = 0, pageSerial = 0, queueSerial = 0;
    bool sendAll = false;
    mutable std::atomic<unsigned> numBlocks { 0 };
    unsigned lastBlocks = 0, requestBlocks = 0;
    juce::uint32 lastBlockTime = 0;
};
} // namespace

std::unique_ptr<wclap_juce::PageExtension> wclap_juce::createPageExtension() { return std::make_unique<Page>(); }

const wclap_juce::PluginInfo& wclap_juce::getPluginInfo()
{
    static const char* const features[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_REVERB,
                                            CLAP_PLUGIN_FEATURE_STEREO, nullptr };

    static const PluginInfo info {
        "com.tilr.reevr",
        "REEV-R",
        "Tilr",
        "https://github.com/tiagolr/reevr",
        JucePlugin_VersionString,
        "Convolution reverb with pattern modulation",
        features,
        "/ui/index.html",
        globals::PLUG_WIDTH,
        globals::PLUG_HEIGHT
    };

    return info;
}
