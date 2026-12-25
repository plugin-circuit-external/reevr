/*
    REEV-R's editor as ui.wasm.

    The original editor runs on the original's processor, which never processes audio here. updateWithoutAudio() does the rest of what
    the original leaves to the audio thread. The kit's bridge carries the parameters and whole states from the host; everything else
    the editor changes goes out in the frames of sync.h, compared once per frame with what the module has, because the original
    changes its processor in a hundred places and tells nobody.

    The exports at the end are called from webclap-ui.js.
*/

#include <emscripten.h>

#include <wclap_juce/editor.h>
#include <wclap_juce/editor_bridge.h>

#include "PluginEditor.h"
#include "WebFonts.h"
#include "sync.h"

EM_JS (void, wclap_js_send, (const void* data, int size), {
    const host = Module["webclapHost"];
    if (host && host.send) host.send (HEAPU8.slice (data, data + size));
});

namespace
{
using namespace reevr_sync;

struct App
{
    std::unique_ptr<juce::ScopedJuceInitialiser_GUI> juce;
    std::unique_ptr<REEVRAudioProcessor> processor;
    std::unique_ptr<juce::webclap::ProcessorBridge> bridge;
    std::unique_ptr<juce::AudioProcessorEditor> editor;

    // what the module has
    Contents patterns;
    Values settings, view;
    juce::MemoryBlock sequencer;
    juce::String impulse;

    int patternSerial = 0, queueSerial = 0, sentQueue = 0, impulseNumber = 0, uiMode = 0;
    bool displayReceived = false, sizeLoaded = false;
    int lastWidth = 0, lastHeight = 0;
    juce::uint32 lastImpulseLoad = 0, lastDisplay = 0, queueTime = 0;
    float scale = 1.0f;
    double pixelRatio = 1.0, startTime = -1.0;
};

App* app = nullptr;

void sendToHost (const void* data, size_t size) { wclap_js_send (data, (int) size); }

void send (Frame type, const juce::MemoryOutputStream& out) { app->bridge->sendPluginFrame (type, out.getData(), out.getDataSize()); }
void send (Frame type, const Values& v) { app->bridge->sendPluginFrame (type, v.data(), v.size() * sizeof (juce::int32)); }

juce::MemoryBlock getSequencer()
{
    const auto& s = *app->processor->sequencer;
    juce::MemoryOutputStream out;
    out.writeBool (s.isOpen);
    out.writeInt (s.isOpen ? s.patternIdx : -1);
    writePoints (out, s.isOpen ? s.backup : std::vector<PPoint>());
    for (const auto& cell : s.cells)
    {
        Cell copy;
        std::memset (&copy, 0, sizeof (copy)); // the padding, or equal cells would differ
        copy.shape = cell.shape;
        copy.lshape = cell.lshape;
        copy.ptool = cell.ptool;
        copy.invertx = cell.invertx;
        copy.minx = cell.minx;
        copy.maxx = cell.maxx;
        copy.miny = cell.miny;
        copy.maxy = cell.maxy;
        copy.tenatt = cell.tenatt;
        copy.tenrel = cell.tenrel;
        copy.skew = cell.skew;
        out.write (&copy, sizeof (copy));
    }
    return out.getMemoryBlock();
}

/** The module has what the editor has: it has just sent it. */
void assumeSynced()
{
    auto& p = *app->processor;
    for (int i = 0; i < numPatterns; ++i)
        app->patterns[(size_t) i] = patternAt (p, i)->getContent();
    app->settings = getSettings (p);
    app->sequencer = getSequencer();
    app->impulse = p.irFile;
}

//==============================================================================
/** Changed amounts from the module don't move the pattern here: the module sends the pattern as well. */
void ignoreRemoteAmounts()
{
    auto& p = *app->processor;
    p.lreverb = (double) p.params.getRawParameterValue ("reverb")->load();
    p.lsend = (double) p.params.getRawParameterValue ("send")->load();
}

/** Follows the module to another pattern. */
void showPattern (int number)
{
    auto& p = *app->processor;
    p.queuedPattern = number;
    p.applyQueuedPattern();
    p.reverbDirty = p.sendDirty = false; // the module sets the amounts
    ignoreRemoteAmounts();
    app->sentQueue = 0;
}

void receivePatterns (juce::MemoryInputStream& in)
{
    if (in.readInt() != app->patternSerial)
        return; // from before the latest edit, the module sends it again
    in.readInt();

    readPatterns (in, [] (int i, const PatternContent& content)
    {
        auto* pattern = patternAt (*app->processor, i);
        app->patterns[(size_t) i] = content;
        if (! (pattern->getContent() == content)) // it would lose the selection
            pattern->setContent (content);
    });
}

/** prepareToPlay()'s part for what the editor shows of the impulse response. */
void prepareImpulse()
{
    auto& p = *app->processor;
    p.impulse->prepare (p.srate);
    p.updateImpulse();
    p.impulse->load (p.irFile, p.irEmbedded);
    p.irDirty = false;
    p.sendChangeMessage();
}

void receiveDisplay (const juce::uint8* data, size_t size)
{
    auto& p = *app->processor;
    Display d;
    if (size < sizeof (d))
        return;
    std::memcpy (&d, data, sizeof (d));
    app->displayReceived = true;
    app->lastDisplay = juce::Time::getMillisecondCounter();

    p.xenv = d.xenv;
    p.yenv = d.yenv;
    p.drawSeek = d.drawSeek != 0;
    p.beatsPerSecond = d.beatsPerSecond;
    p.secondsPerBar = d.secondsPerBar;
    p.secondsPerBeat = d.secondsPerBeat;
    p.monpos = d.monpos;

    if (p.playing && d.playing == 0)
        p.onStop(); // hides the latency warning
    p.playing = d.playing != 0;

    if (d.srate != p.srate || p.getSampleRate() != d.srate)
    {
        p.srate = d.srate;
        p.setRateAndBufferSizeDetails (d.srate, 512);
        if (app->editor != nullptr)
            prepareImpulse();
        p.refresh();
    }

    // The module's audio thread changes the pattern, in time with the song or by a note
    if (d.queueSerial == app->queueSerial && d.queuedPattern == 0 && (p.queuedPattern == 0 || p.queuedPattern == app->sentQueue))
    {
        if (d.pattern != p.pattern->index && d.pattern >= 0 && d.pattern < 12)
            showPattern (d.pattern + 1);
        p.queuedPattern = app->sentQueue = 0;
    }

    juce::MemoryInputStream in (data + sizeof (d), size - sizeof (d), false);
    const auto read = [&in] (float* to, int count, int capacity)
    {
        const auto n = juce::jlimit (0, capacity, count);
        in.read (to, n * (int) sizeof (float));
        in.skipNextBytes ((count - n) * (int) sizeof (float));
    };
    if ((d.arrays & Display::waves) != 0)
    {
        read (p.preSamples.data(), d.waveWidth, (int) p.preSamples.size());
        read (p.postSamples.data(), d.waveWidth, (int) p.postSamples.size());
    }
    if ((d.arrays & Display::monitor) != 0)
        read (p.monSamples.data(), d.monitorWidth, (int) p.monSamples.size());
    if ((d.arrays & Display::eq) != 0)
    {
        read (p.eqBuffer.data(), fftSamples, fftSamples);
        p.eqWriteIndex = fftSamples;
        p.eqFFTReady = true;
    }
    if ((d.arrays & Display::bands) != 0)
    {
        read (p.bandsFFTBuffer.data(), fftSamples, fftSamples);
        p.bandsFFTWriteIndex = fftSamples;
        p.bandsFFTReady = true;
    }
}

void receiveFrame (juce::uint8 type, const juce::uint8* payload, size_t size)
{
    juce::MemoryInputStream in (payload, size, false);
    if (type == Frame::patterns)
        receivePatterns (in);
    else if (type == Frame::display)
        receiveDisplay (payload, size);
    else if (type == Frame::view)
    {
        app->view = readValues (payload, size);
        setView (*app->processor, app->view);
        app->uiMode = getUIMode (app->view);
    }
}

//==============================================================================
/** The page keeps a picked folder only until the next file dialog. */
void keepPickedFolder()
{
    auto& p = *app->processor;
    if (! p.irDir.startsWith ("/picked/"))
        return;

    const juce::File picked (p.irDir);
    const auto kept = juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("impulses").getChildFile (picked.getFileName());
    kept.deleteRecursively();
    kept.getParentDirectory().createDirectory();
    if (! picked.moveFileTo (kept))
        return;
    p.irDir = kept.getFullPathName();
    p.saveSettings();
    for (auto* child : app->editor->getChildren())
        if (auto* selector = dynamic_cast<FileSelector*> (child))
        {
            selector->readDir();
            selector->repaint();
        }
}

void sendImpulse()
{
    auto& p = *app->processor;
    if (p.irFile == app->impulse)
        return;

    const auto path = p.irFile;
    auto file = path.isEmpty() ? nullptr : p.irEmbedded != nullptr && p.irEmbedded->path == path ? p.irEmbedded : p.impulse->embed (path);
    if (file != nullptr && file->data.getSize() > maxImpulse)
        file = nullptr;
    p.loadImpulse (file != nullptr ? path : juce::String(), file); // the original loads its own for a file it can't read
    app->impulse = p.irFile;
    ++app->impulseNumber;

    const auto total = file != nullptr ? file->data.getSize() : 0;
    size_t position = 0;
    do
    {
        const auto length = juce::jmin (impulsePiece, total - position);
        juce::MemoryOutputStream out;
        out.writeInt (app->impulseNumber);
        out.writeInt ((int) total);
        out.writeInt ((int) position);
        out.writeInt (file != nullptr ? file->pair : 0);
        out.writeString (p.irFile);
        if (length > 0)
            out.write (juce::addBytesToPointer (file->data.getData(), position), length);
        send (Frame::impulse, out);
        position += length;
    } while (position < total);
}

/** What the user has changed since the last frame. */
void sendEdits()
{
    auto& p = *app->processor;

    const auto sendQueue = [&p]
    {
        juce::MemoryOutputStream out;
        out.writeInt (app->queueSerial);
        out.writeInt (p.queuedPattern);
        send (Frame::queuePattern, out);
    };
    if (p.queuedPattern != 0 && p.queuedPattern != app->sentQueue)
    {
        app->sentQueue = p.queuedPattern;
        ++app->queueSerial;
        app->queueTime = juce::Time::getMillisecondCounter();
        sendQueue();
    }
    // While the audio runs, display frames keep coming until the module has changed the pattern. Where the host has stopped it,
    // the module may not even be able to answer
    if (const auto time = juce::Time::getMillisecondCounter();
        p.queuedPattern != 0 && time - app->queueTime > 300 && time - app->lastDisplay > 300)
    {
        sendQueue();
        showPattern (p.queuedPattern);
    }

    if (auto settings = getSettings (p); settings != app->settings)
        send (Frame::settings, app->settings = std::move (settings));

    if (auto view = getView (p); view != app->view)
        send (Frame::view, app->view = std::move (view));

    if (auto sequencer = getSequencer(); sequencer != app->sequencer)
    {
        app->bridge->sendPluginFrame (Frame::sequencer, sequencer.getData(), sequencer.getSize());
        app->sequencer = std::move (sequencer);
    }

    const auto sendPatterns = [&p] (int moved, bool withContent)
    {
        juce::MemoryOutputStream out;
        out.writeInt (app->patternSerial + 1);
        out.writeInt (moved);
        auto changed = moved != 0;
        for (int i = 0; i < numPatterns; ++i)
        {
            auto content = patternAt (p, i)->getContent();
            if (app->patterns[(size_t) i] == content)
                continue;
            changed = true;
            if (withContent)
                writePattern (out, i, content);
            app->patterns[(size_t) i] = std::move (content);
        }
        if (changed)
        {
            ++app->patternSerial;
            send (Frame::patterns, out);
        }
    };

    sendPatterns ((p.reverbDirty ? reverbMoved : 0) | (p.sendDirty ? sendMoved : 0), true);
    sendImpulse();

    const auto now = juce::Time::getMillisecondCounter();
    const auto loadImpulse = p.irDirty && (app->lastImpulseLoad == 0 || now - app->lastImpulseLoad >= CONV_LOAD_COOLDOWN);
    p.updateWithoutAudio (loadImpulse);
    if (loadImpulse)
    {
        app->lastImpulseLoad = juce::Time::getMillisecondCounter();
        app->impulse = p.irFile; // empty if the module can't read it either
    }

    // The amounts' knobs reshape the pattern, which the module does itself when it gets their value
    sendPatterns (0, false);
}

//==============================================================================
/** The original scales its window with the desktop's scale factor. */
juce::Rectangle<int> getWindowSize()
{
    return (app->editor->getLocalBounds().toFloat() * juce::Desktop::getInstance().getGlobalScaleFactor()).getSmallestIntegerContainer();
}

void followSize()
{
    if (const auto scale = juce::Desktop::getInstance().getGlobalScaleFactor(); scale != app->scale)
    {
        app->scale = scale;
        app->editor->removeFromDesktop(); // the window's bounds are from the old scale
        app->editor->addToDesktop (0);
    }

    const auto size = getWindowSize();
    if (size.getWidth() == app->lastWidth && size.getHeight() == app->lastHeight)
        return;

    app->lastWidth = size.getWidth();
    app->lastHeight = size.getHeight();
    app->bridge->sendResize (app->lastWidth, app->lastHeight);
}

void createEditor()
{
    auto& p = *app->processor;
    p.updateWithoutAudio (false);
    prepareImpulse();
    p.saveSettings(); // the editor loads them from the file, which must have what the module has kept
    app->editor.reset (p.createEditorIfNeeded());
    app->editor->setResizable (true, true); // the host's window has no edges to drag
    app->editor->setTopLeftPosition (0, 0);
    const auto size = getWindowSize();
    app->lastWidth = size.getWidth();
    app->lastHeight = size.getHeight();
    juce::webclap::setDesktop (app->lastWidth, app->lastHeight, app->pixelRatio);

    app->scale = juce::Desktop::getInstance().getGlobalScaleFactor();
    app->editor->addToDesktop (0);
    app->editor->setVisible (true);
    app->bridge->sendResize (app->lastWidth, app->lastHeight);
    p.setUIMode ((UIMode) juce::jlimit (0, 3, app->uiMode));
    for (int i = 24; i < numPatterns; ++i) // the settings file has rounded them
        app->patterns[(size_t) i] = patternAt (p, i)->getContent();
}
} // namespace

extern "C"
{
EMSCRIPTEN_KEEPALIVE void wclap_ui_set_screen (int width, int height)
{
    juce::webclap::setScreenSize (width, height);
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_init (double pixelRatio)
{
    if (app != nullptr)
        return 1;

    app = new App();
    app->pixelRatio = pixelRatio;

    juce::webclap::registerFont (WebFonts::DejaVuSans_ttf, (size_t) WebFonts::DejaVuSans_ttfSize, true);
    juce::webclap::registerFont (WebFonts::DejaVuSansBold_ttf, (size_t) WebFonts::DejaVuSansBold_ttfSize);
    juce::webclap::setDesktop (16, 16, pixelRatio);

    app->juce = std::make_unique<juce::ScopedJuceInitialiser_GUI>();
    app->processor = std::make_unique<REEVRAudioProcessor>();
    assumeSynced();
    app->bridge = std::make_unique<juce::webclap::ProcessorBridge> (*app->processor, sendToHost);
    app->bridge->onRemoteState = []
    {
        if (app->processor->queuedPattern != 0)
            showPattern (app->processor->queuedPattern);
        assumeSynced();
        app->sizeLoaded = true;
    };
    app->bridge->onRemoteValue = [] (juce::uint32, double) { ignoreRemoteAmounts(); };
    app->bridge->onPluginFrame = receiveFrame;
    app->bridge->sendStateChange = [] { return true; }; // sendEdits() has sent it
    app->bridge->sendHello();
    return 1;
}

/** Returns the number of dirty rectangles to copy to the canvas. */
EMSCRIPTEN_KEEPALIVE int wclap_ui_frame (double timeMs)
{
    if (app == nullptr)
        return 0;

    if (app->startTime < 0)
        app->startTime = timeMs;

    // Without an answer from the module after a second, it shows the defaults
    if (app->editor == nullptr && ((app->bridge->getSnapshotsReceived() > 0 && app->displayReceived) || timeMs - app->startTime > 1000.0))
        createEditor();
    else if (app->editor != nullptr && app->sizeLoaded)
    {
        juce::Desktop::getInstance().setGlobalScaleFactor (app->processor->scale);
        app->editor->setSize (app->processor->plugWidth, app->processor->plugHeight);
    }
    app->sizeLoaded = false;

    const auto changed = juce::webclap::tick (timeMs);

    if (app->editor != nullptr)
    {
        followSize();
        keepPickedFolder();
        sendEdits();
    }

    app->bridge->flush();

    return changed ? (int) juce::webclap::getDirtyRects().size() : 0;
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_set_desktop (int width, int height, double pixelRatio)
{
    if (app != nullptr)
        app->pixelRatio = pixelRatio;

    juce::webclap::setDesktop (width, height, pixelRatio);
}

EMSCRIPTEN_KEEPALIVE const uint8_t* wclap_ui_framebuffer() { return juce::webclap::getFramebuffer(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_width()      { return juce::webclap::getFramebufferWidth(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_height()     { return juce::webclap::getFramebufferHeight(); }

/** x, y, width, height per rectangle, physical pixels. */
EMSCRIPTEN_KEEPALIVE const int* wclap_ui_dirty_rects()
{
    return reinterpret_cast<const int*> (juce::webclap::getDirtyRects().data());
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_mouse (int type, float x, float y, int buttons, int modifiers)
{
    juce::webclap::mouse ((juce::webclap::MouseEventType) type, x, y, buttons, modifiers);
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_wheel (float x, float y, float deltaX, float deltaY, int isSmooth, int modifiers)
{
    return juce::webclap::wheel (x, y, deltaX, deltaY, isSmooth != 0, modifiers) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_key (int isDown, int keyCode, int textCharacter, int modifiers)
{
    return juce::webclap::key (isDown != 0, keyCode, (juce::juce_wchar) textCharacter, modifiers) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_focus (int hasFocus) { juce::webclap::focus (hasFocus != 0); }

EMSCRIPTEN_KEEPALIVE void wclap_ui_clipboard (const char* utf8)
{
    juce::webclap::setClipboardText (juce::String::fromUTF8 (utf8));
}

/** A protocol frame from the DSP side (relayed by the host). */
EMSCRIPTEN_KEEPALIVE void wclap_ui_receive (const uint8_t* data, int size)
{
    if (app != nullptr)
        app->bridge->receive (data, (size_t) size);
}

/** Parameter list as JSON, for test hosts that have no DSP module to ask. Not part of the protocol. */
EMSCRIPTEN_KEEPALIVE const char* wclap_ui_describe()
{
    static std::string json;

    if (app == nullptr)
        return "[]";

    juce::Array<juce::var> list;

    for (auto* parameter : app->processor->getParameters())
    {
        auto* object = new juce::DynamicObject();
        object->setProperty ("id", (juce::int64) juce::webclap::ProcessorBridge::clapIdFor (*parameter));
        object->setProperty ("name", parameter->getName (64));
        object->setProperty ("value", parameter->getValue());
        object->setProperty ("text", parameter->getCurrentValueAsText());
        list.add (juce::var (object));
    }

    json = juce::JSON::toString (juce::var (list), true).toStdString();
    return json.c_str();
}

/** Display text for a normalised value, for the same test hosts. */
EMSCRIPTEN_KEEPALIVE const char* wclap_ui_value_text (uint32_t clapId, double value)
{
    static std::string text;

    if (app == nullptr)
        return "";

    if (auto* parameter = app->bridge->findParameter (clapId))
        text = parameter->getText ((float) value, 32).toStdString();
    else
        text.clear();

    return text.c_str();
}
}
