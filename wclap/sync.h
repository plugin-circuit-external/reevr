/*
    What REEV-R's two halves exchange beside parameters and whole states, in frames of the port's own types.

    The patterns, the settings in the menus and the loaded impulse response aren't parameters. Sending the whole state for each of
    them would reload the impulse response on every step of a drag, so each has a frame. The page counts its changes to the
    patterns (serial); what the module sends back carries the last count it has seen, so an old answer never undoes a newer edit.
*/

#pragma once

#include <wclap_juce/protocol.h>

#include "PluginProcessor.h"

#include <array>
#include <cstring>

namespace reevr_sync
{
enum Frame : juce::uint8
{
    patterns = juce::webclap::protocol::firstPluginType, // both ways: serial, flags (Moved), then the patterns that differ
    settings,     // page to module: what the state has beside parameters and patterns
    view,         // both ways: what the original keeps while its editor is closed, but not in the state
    sequencer,    // page to module: the sequencer's cells, and what the pattern was before it opened
    queuePattern, // page to module: serial, pattern 1..12; again with the same serial if there is no answer
    impulse,      // page to module: a piece of the file: number of the load, total size, position, pair, path, data
    display       // module to page
};

/** The original sets the reverb and send amounts to the average of a pattern the user has changed. */
enum Moved { reverbMoved = 1, sendMoved = 2 };

constexpr int numPatterns = 24 + globals::PAINT_PATS;
constexpr size_t impulsePiece = 256 * 1024, maxImpulse = 32 * 1024 * 1024;

inline Pattern* patternAt (REEVRAudioProcessor& p, int i) { return p.getPattern (i < 24 ? i : i - 24 + globals::PAINT_PATS_IDX); }

using Contents = std::array<PatternContent, numPatterns>;

inline void writePoints (juce::OutputStream& out, const std::vector<PPoint>& points)
{
    out.writeInt ((int) points.size());
    for (const auto& p : points)
    {
        out.writeDouble (p.x);
        out.writeDouble (p.y);
        out.writeDouble (p.tension);
        out.writeInt (p.type);
        out.writeBool (p.clearsTails);
    }
}

inline std::vector<PPoint> readPoints (juce::InputStream& in)
{
    std::vector<PPoint> points;
    for (auto n = in.readInt(); n > 0 && ! in.isExhausted(); --n)
    {
        PPoint p {};
        p.x = in.readDouble();
        p.y = in.readDouble();
        p.tension = in.readDouble();
        p.type = in.readInt();
        p.clearsTails = in.readBool();
        points.push_back (p);
    }
    return points;
}

inline void writePattern (juce::OutputStream& out, int index, const PatternContent& c)
{
    out.writeInt (index);
    out.writeDouble (c.clearY);
    writePoints (out, c.points);
    writePoints (out, c.rawpoints);
}

template <typename Callback>
void readPatterns (juce::InputStream& in, Callback&& callback)
{
    while (! in.isExhausted())
    {
        const auto index = in.readInt();
        PatternContent c;
        c.clearY = in.readDouble();
        c.points = readPoints (in);
        c.rawpoints = readPoints (in);
        if (juce::isPositiveAndBelow (index, numPatterns))
            callback (index, c);
    }
}

/** Calls f with every setting the state has. */
template <typename F>
void forEachSetting (REEVRAudioProcessor& p, F&& f)
{
    f (p.currentProgram); f (p.alwaysPlaying); f (p.dualSmooth); f (p.dualTension); f (p.triggerChn); f (p.useSidechain);
    f (p.outputCC); f (p.outputCCChan); f (p.outputATMIDI); f (p.bipolarCC); f (p.outputCV); f (p.paintTool); f (p.paintPage);
    f (p.pointMode); f (p.linkSeqToGrid); f (p.audioIgnoreHitsWhilePlaying); f (p.midiTriggerChn); f (p.revenvSidechain);
    f (p.revenvAutoRel); f (p.sendenvSidechain); f (p.resenvAutoRel);
}

/** Those it doesn't have. The first four change the sound. */
template <typename F>
void forEachView (REEVRAudioProcessor& p, F&& f)
{
    f (p.useMonitor); f (p.revenvMonitor); f (p.sendenvMonitor); f (p.sendEditMode);
    f (p.viewW); f (p.monW); f (p.eqtab); f (p.showBandsEditor); f (p.showAudioKnobs); f (p.showEnvelopeKnobs);
    f (p.showFileSelector); f (p.plugWidth); f (p.plugHeight);
}

using Values = std::vector<juce::int32>;

inline Values getSettings (REEVRAudioProcessor& p)
{
    Values v;
    forEachSetting (p, [&v] (auto& field) { v.push_back ((juce::int32) field); });
    return v;
}

inline Values getView (REEVRAudioProcessor& p)
{
    Values v;
    forEachView (p, [&v] (auto& field) { v.push_back ((juce::int32) field); });
    v.push_back (juce::roundToInt (p.scale * 100.0f));
    v.push_back ((juce::int32) p.uimode);
    return v;
}

inline Values readValues (const void* data, size_t size)
{
    Values v (size / sizeof (juce::int32));
    std::memcpy (v.data(), data, v.size() * sizeof (juce::int32));
    return v;
}

struct Assign
{
    const Values& values;
    size_t next = 0;

    template <typename T>
    void operator() (T& field)
    {
        if (next < values.size())
            field = (T) values[next];
        ++next;
    }
};

inline void setSettings (REEVRAudioProcessor& p, const Values& v)
{
    Assign assign { v };
    forEachSetting (p, assign);
}

/** The module draws waves into arrays of MAX_PLUG_WIDTH samples, up to and including these positions. */
inline void setView (REEVRAudioProcessor& p, Values v)
{
    for (size_t i : { size_t (4), size_t (5) }) // viewW, monW
        if (i < v.size())
            v[i] = juce::jlimit (1, globals::MAX_PLUG_WIDTH - 1, v[i]);
    Assign assign { v };
    forEachView (p, assign);
    if (assign.next < v.size())
        p.scale = (float) juce::jlimit (100, 200, v[assign.next]) / 100.0f;
}

inline int getUIMode (const Values& v) { return v.empty() ? 0 : v.back(); }

/** What the module's audio thread knows and the editor draws. Followed by the arrays named in `arrays`. */
struct Display
{
    enum Arrays { waves = 1, monitor = 2, eq = 4, bands = 8 };

    double xenv, yenv, beatsPerSecond, secondsPerBar, secondsPerBeat, srate;
    juce::int32 pattern, queuedPattern, queueSerial, latency;
    float monpos;
    juce::int32 arrays, waveWidth, monitorWidth;
    juce::int32 blocks; // while a pattern is queued, the audio blocks so far: the page sees that the audio runs
    juce::uint8 drawSeek, playing, unused[2];
};

constexpr int fftSamples = 1 << globals::EQ_FFT_ORDER; // the editor shows the last 4096
static_assert (globals::EQ_FFT_ORDER == globals::BANDS_FFT_ORDER);
} // namespace reevr_sync
