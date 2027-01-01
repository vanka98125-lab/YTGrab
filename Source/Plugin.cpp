#include <juce_audio_utils/juce_audio_utils.h>
#include <regex>
using namespace juce;
static String ru(const char* s) { return String::fromUTF8(s); }

struct Proc : AudioProcessor, private Thread {
    AudioFormatManager formats;
    AudioTransportSource transport;
    std::unique_ptr<AudioFormatReaderSource> source;
    CriticalSection lock;
    File file; String status = ru("Вставьте ссылку и нажмите «Скачать»"), url;
    std::atomic<bool> busy { false };

    Proc() : AudioProcessor(BusesProperties().withInput("In", AudioChannelSet::stereo(), true).withOutput("Out", AudioChannelSet::stereo(), true)), Thread("ytdlp")
    { formats.registerBasicFormats(); loadHistory(); }
    ~Proc() override { stopThread(5000); transport.setSource(nullptr); }

    struct Track { File f; int bpm = 0; String key; int secs = 0; int hz = 0; };
    std::atomic<int> width { 544 };
    Array<Track> history; std::atomic<bool> useCookies { false };
    Array<Track> getHistory() { const ScopedLock l(lock); return history; }
    Track current() { const ScopedLock l(lock); for (auto& t : history) if (t.f == file) return t; return {}; }
    static File db() { return music().getChildFile("history.txt"); }
    void save() {
        String s;
        for (auto& t : history) s << t.f.getFullPathName() << "\t" << t.bpm << "\t" << t.key << "\t" << t.secs << "\t" << t.hz << "\n";
        db().replaceWithText(s, false, false, "\n");
    }
    void loadHistory() {
        for (auto& line : StringArray::fromLines(db().loadFileAsString())) {
            auto c = StringArray::fromTokens(line, "\t", "");
            if (c.size() >= 4 && File(c[0]).existsAsFile()) history.add({ File(c[0]), c[1].getIntValue(), c[2], c[3].getIntValue(), c.size() > 4 ? c[4].getIntValue() : 0 });
        }
    }
    void scaleBpm(double k) {
        const ScopedLock l(lock);
        for (auto& t : history) if (t.f == file) t.bpm = roundToInt(t.bpm * k);
        save();
    }
    void analyze(const File& f) {
        std::unique_ptr<AudioFormatReader> r(formats.createReaderFor(f));
        if (r == nullptr) return;
        const double sr = r->sampleRate;
        Track t { f, 0, {}, (int) (r->lengthInSamples / sr) };
        const int n = (int) jmin<int64>(r->lengthInSamples, (int64) (sr * 60));
        AudioBuffer<float> b(2, n);
        r->read(&b, 0, n, (r->lengthInSamples - n) / 2, true, true);
        const float* x = b.getReadPointer(0);
        // темп: автокорреляция атак
        std::vector<double> on; double prev = 0;
        for (int i = 0; i + 512 <= n; i += 512) {
            double e = 0; for (int j = 0; j < 512; ++j) e += std::abs(x[i + j]);
            on.push_back(jmax(0.0, e - prev)); prev = e;
        }
        double best = 0;
        for (int bpm = 70; bpm <= 180; ++bpm) {
            const double lag = 60.0 * sr / 512 / bpm * 4; double s = 0;
            for (size_t i = 0; i + (size_t) lag + 1 < on.size(); ++i) {
                const double at = i + lag; const size_t k = (size_t) at;
                s += on[i] * (on[k] + (at - k) * (on[k + 1] - on[k]));
            }
            if (s > best) { best = s; t.bpm = bpm; }
        }
        // строй и тональность: ищем сдвиг в центах с самой сильной энергией нот
        double chroma[12] {}, bestSum = -1;
        for (int cents = -48; cents <= 48 && ! threadShouldExit(); cents += 4) {
            double now[12] {}, sum = 0;
            for (int start = 0; start + 32768 <= n && ! threadShouldExit(); start += 32768)
                for (int note = 48; note < 84; ++note) {
                    const double hz = 440 * std::pow(2.0, (note - 69 + cents / 100.0) / 12.0);
                    const double c = 2 * std::cos(MathConstants<double>::twoPi * hz * 4 / sr);
                    double a = 0, d = 0;
                    for (int i = 0; i < 32768; i += 4) { const double v = x[start + i] + c * a - d; d = a; a = v; }
                    const double mag = std::sqrt(jmax(0.0, a * a + d * d - c * a * d));
                    now[note % 12] += mag; sum += mag;
                }
            if (sum > bestSum) {
                bestSum = sum; std::copy(now, now + 12, chroma);
                t.hz = std::abs(cents) <= 4 ? 440 : roundToInt(440 * std::pow(2.0, cents / 1200.0));
            }
        }
        const double prof[2][12] { { 6.35,2.23,3.48,2.33,4.38,4.09,2.52,5.19,2.39,3.66,2.29,2.88 },
                                   { 6.33,2.68,3.52,5.38,2.6,3.53,2.54,4.75,3.98,2.69,3.34,3.17 } };
        const char* notes[] { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        double top = -1e30;
        for (int m = 0; m < 2; ++m) {
            double mean = 0, norm = 0;
            for (double v : prof[m]) mean += v / 12;
            for (double v : prof[m]) norm += (v - mean) * (v - mean);
            for (int k = 0; k < 12; ++k) {
                double s = 0; for (int i = 0; i < 12; ++i) s += chroma[(i + k) % 12] * (prof[m][i] - mean);
                if (s / std::sqrt(norm) > top) { top = s / std::sqrt(norm); t.key = String(notes[k]) + (m ? "m" : ""); }
            }
        }
        // значения из названия точнее анализа
        const std::string name = f.getFileNameWithoutExtension().toStdString();
        std::smatch m;
        if (std::regex_search(name, m, std::regex("(\\d{2,3})\\s*bpm", std::regex::icase))) t.bpm = std::stoi(m[1]);
        if (std::regex_search(name, m, std::regex("\\b([A-G][#b]?)\\s*(minor|major|min|maj|m)\\b")))
            t.key = String(m[1].str()) + (m[2] == "major" || m[2] == "maj" ? "" : "m");
        const ScopedLock l(lock);
        for (int i = history.size(); --i >= 0;) if (history.getReference(i).f == f) history.remove(i);
        history.insert(0, t); history.removeRange(20, 100); save();
    }

    static File tools() { return File::getSpecialLocation(File::userApplicationDataDirectory).getChildFile("YTGrab"); }
    static File music() { return File::getSpecialLocation(File::userMusicDirectory).getChildFile("YTGrab"); }

    void setStatus(const String& s) { const ScopedLock l(lock); status = s; }
    String getStatus() { const ScopedLock l(lock); return status; }
    File getFile() { const ScopedLock l(lock); return file; }

    bool load(const File& f) {
        auto* r = formats.createReaderFor(f);
        if (r == nullptr) return false;
        const auto rate = r->sampleRate;
        auto next = std::make_unique<AudioFormatReaderSource>(r, true);
        const ScopedLock l(lock);
        transport.setSource(next.get(), 0, nullptr, rate);
        source = std::move(next); file = f;
        return true;
    }

    void download(const String& link) {
        if (busy) return;
        if (! (link.startsWith("https://") && (link.contains("youtube.com/") || link.contains("youtu.be/"))))
            return setStatus(ru("Нужна ссылка вида https://youtube.com/… или https://youtu.be/…"));
        if (! tools().getChildFile("yt-dlp.exe").existsAsFile())
            return setStatus(ru("Нет yt-dlp.exe в папке ") + tools().getFullPathName());
        url = link; busy = true;
        setStatus(ru("Скачиваю и конвертирую"));
        startThread();
    }

    void run() override {
        music().createDirectory();
        const auto log = music().getChildFile("last-path.txt");
        log.deleteFile();
        StringArray args { tools().getChildFile("yt-dlp.exe").getFullPathName(),
            "--no-playlist", "-x", "--audio-format", "mp3", "--audio-quality", "0",
            "--ffmpeg-location", tools().getFullPathName(),
            "--js-runtimes", "deno:" + tools().getChildFile("deno.exe").getFullPathName(),
            "--windows-filenames", "-o", music().getFullPathName() + "\\%(title).100s [%(id)s].%(ext)s",
            "--print-to-file", "after_move:filepath", log.getFullPathName(),
            "--quiet", "--no-warnings", "--", url };
        if (useCookies) args.insert(1, "--cookies-from-browser=firefox");
        ChildProcess p;
        String out;
        if (p.start(args)) {
            char buf[512];
            while (! threadShouldExit()) {
                const int n = p.readProcessOutput(buf, sizeof(buf));
                if (n <= 0) { if (! p.isRunning()) break; wait(50); continue; }
                out = (out + String::fromUTF8(buf, n)).getLastCharacters(600);
            }
            if (threadShouldExit()) p.kill();
        }
        const File result(log.loadFileAsString().trim());
        if (log.existsAsFile() && result.existsAsFile() && load(result)) {
            setStatus(ru("Определяю темп и тональность"));
            analyze(result);
            setStatus(ru("Готово. Перетащите волну в Playlist или Channel Rack"));
        }
        else
            setStatus(ru("Не удалось скачать: ") + out.trim().getLastCharacters(200));
        busy = false;
    }

    void prepareToPlay(double sr, int n) override { preview.setSize(2, n); transport.prepareToPlay(n, sr); }
    void releaseResources() override { transport.releaseResources(); }
    void processBlock(AudioBuffer<float>& b, MidiBuffer&) override {
        // звук дорожки проходит без изменений, прослушивание добавляется сверху
        preview.setSize(2, b.getNumSamples(), false, false, true);
        transport.getNextAudioBlock(AudioSourceChannelInfo(preview));
        for (int c = 0; c < jmin(2, b.getNumChannels()); ++c) b.addFrom(c, 0, preview, c, 0, b.getNumSamples());
    }
    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "YTGrab"; }
    bool acceptsMidi() const override { return false; }
    AudioBuffer<float> preview;
    bool isBusesLayoutSupported(const BusesLayout& l) const override {
        return l.getMainOutputChannelSet() == AudioChannelSet::stereo() && l.getMainInputChannelSet() == AudioChannelSet::stereo();
    }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    void getStateInformation(MemoryBlock& m) override {
        MemoryOutputStream(m, false).writeString(getFile().getFullPathName());
    }
    void setStateInformation(const void* d, int n) override {
        const auto path = MemoryInputStream(d, (size_t) n, false).readString();
        if (File::isAbsolutePath(path) && File(path).existsAsFile()) load(File(path));
    }
};

const Colour bg(0xff0a0a0b), card(0xff141416), silver(0xff96979c), white(0xffececee), grey(0xff77787e), violet(0xffa58cff);
struct Depth : LookAndFeel_V4 {
    void drawButtonBackground(Graphics& g, Button& b, const Colour&, bool over, bool down) override {
        const bool knob = b.getComponentID() == "knob";
        auto r = b.getLocalBounds().toFloat().reduced(knob ? 7.0f : 3.0f);
        Path path;
        if (knob) path.addEllipse(r); else path.addRoundedRectangle(r, 9.0f);
        DropShadow(Colours::black.withAlpha(0.7f), down ? 3 : 7, { 0, down ? 1 : 3 }).drawForPath(g, path);
        const Colour top(over ? 0xff4a4a55 : 0xff36363e), bottom(0xff101012);
        g.setGradientFill(ColourGradient(down ? bottom : top, 0, r.getY(), down ? top : bottom, 0, r.getBottom(), false));
        g.fillPath(path);
        g.setColour(Colours::white.withAlpha(0.22f)); g.strokePath(path, PathStrokeType(1.0f));
    }
    Font getTextButtonFont(TextButton& b, int h) override { return Font(FontOptions(b.getComponentID() == "knob" ? 30.0f : jmin(15.0f, h * 0.6f))); }
};
struct Editor : Component, private Timer {
    Depth depth;
    Proc& p;
    TextEditor link; TextButton get, cookies, folder, play, half, twice;
    AudioThumbnailCache cache { 2 }; AudioThumbnail thumb;
    File shown;
    const Rectangle<int> wave { 200, 260, 416, 220 };

    Editor(Proc& pr) : p(pr), thumb(256, pr.formats, cache) {
        link.setTextToShowWhenEmpty("https://youtube.com/watch?v=...", grey);
        link.setFont(FontOptions(16.0f)); link.setIndents(14, 14);
        link.setColour(TextEditor::backgroundColourId, bg);
        link.setColour(TextEditor::textColourId, white);
        link.onReturnKey = [this] {
            if (link.isEmpty()) link.setText(SystemClipboard::getTextFromClipboard().trim());
            p.download(link.getText().trim());
        };
        get.setButtonText(ru("↓")); get.onClick = link.onReturnKey;
        get.setComponentID("knob");
        cookies.onClick = [this] { p.useCookies = ! p.useCookies; };
        folder.setButtonText(ru("Папка")); folder.onClick = [this] { Proc::music().createDirectory(); Proc::music().startAsProcess(); };
        play.onClick = [this] {
            if (p.transport.isPlaying()) p.transport.stop();
            else { if (p.transport.hasStreamFinished()) p.transport.setPosition(0); p.transport.start(); }
        };
        half.setButtonText(ru("½")); half.onClick = [this] { p.scaleBpm(0.5); };
        twice.setButtonText(ru("×2")); twice.onClick = [this] { p.scaleBpm(2.0); };
        for (auto* b : { &get, &cookies, &folder, &play, &half, &twice }) {
            b->setColour(TextButton::buttonColourId, bg);
            b->setColour(TextButton::textColourOffId, white);
            addAndMakeVisible(b);
        }
        addAndMakeVisible(link);
        setLookAndFeel(&depth);
        setSize(640, 740); startTimerHz(20);
    }
    ~Editor() override { setLookAndFeel(nullptr); }
    void timerCallback() override {
        const auto f = p.getFile();
        if (f != shown) { shown = f; thumb.setSource(new FileInputSource(f)); }
        get.setEnabled(! p.busy);
        cookies.setButtonText(ru(p.useCookies ? "Куки: Firefox" : "Куки: выкл"));
        play.setButtonText(ru(p.transport.isPlaying() ? "Пауза" : "Слушать"));
        repaint();
    }
    static String time(int s) { return String(s / 60) + ":" + String(s % 60).paddedLeft('0', 2); }
    static String pretty(const String& k) {
        if (k.isEmpty()) return "-";
        return k.endsWithChar('m') ? k.dropLastCharacters(1) + " minor" : k + " major";
    }
    void box(Graphics& g, Rectangle<int> r, Colour c) {
        const auto f = r.toFloat();
        Path path; path.addRoundedRectangle(f, 16.0f);
        DropShadow(Colours::black.withAlpha(0.8f), 18, { 0, 8 }).drawForPath(g, path);
        g.setGradientFill(ColourGradient(c.brighter(0.12f), f.getX(), f.getY(), c.darker(0.25f), f.getX(), f.getBottom(), false));
        g.fillPath(path);
        g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.28f), f.getX(), f.getY(), Colours::white.withAlpha(0.02f), f.getX(), f.getBottom(), false));
        g.strokePath(path, PathStrokeType(1.2f));
    }
    void glow(Graphics& g, Point<float> c, float radius, Colour colour) {
        g.setGradientFill(ColourGradient(colour, c.x, c.y, colour.withAlpha(0.0f), c.x + radius, c.y, true));
        g.fillEllipse(c.x - radius, c.y - radius, radius * 2, radius * 2);
    }
    void text(Graphics& g, const String& s, Rectangle<int> r, float size, Colour c, Justification j = Justification::centredLeft) {
        g.setColour(c); g.setFont(FontOptions(size)); g.drawText(s, r, j);
    }
    void paint(Graphics& g) override {
        g.fillAll(bg);
        glow(g, { 120.0f, 0.0f }, 420.0f, violet.withAlpha(0.16f));
        text(g, "ytgrab", { 24, 14, 250, 40 }, 36.0f, white);
        text(g, ru("youtube → fl mixer"), { 24, 54, 250, 22 }, 15.0f, grey);
        glow(g, { 494.0f, 46.0f }, 16.0f, p.busy ? Colours::orange : Colours::limegreen);
        String dots = p.busy ? String::repeatedString(".", (int) (Time::getMillisecondCounter() / 400 % 4)) : String();
        box(g, { 24, 90, 592, 150 }, silver);
        g.setColour(Colours::white.withAlpha(0.07f));
        for (int y = 98; y < 234; y += 3) g.drawHorizontalLine(y, 34.0f, 606.0f);
        text(g, ru("ССЫЛКА"), { 44, 100, 200, 22 }, 14.0f, bg);
        g.setColour(bg); g.setFont(FontOptions(13.0f));
        g.drawFittedText(p.getStatus() + dots, 44, 180, 340, 52, Justification::centredLeft, 3);
        const auto t = p.current();
        const String names[] { "BPM", ru("ТОНАЛЬНОСТЬ"), ru("СТРОЙ, A4"), ru("ДЛИНА") };
        const String vals[] { t.bpm ? String(t.bpm) : String("-"), pretty(t.key), t.hz ? String(t.hz) + ru(" Гц") : String("-"), time(t.secs) };
        for (int i = 0; i < 4; ++i) {
            const int y = 260 + i * 56;
            box(g, { 24, y, 164, 50 }, card);
            text(g, names[i], { 36, y + 4, 140, 16 }, 11.0f, grey);
            text(g, vals[i], { 36, y + 19, 140, 30 }, 26.0f, i == 2 && t.hz && t.hz != 440 ? Colours::orange : white);
        }
        box(g, wave, card);
        text(g, shown.getFileNameWithoutExtension(), { 216, 270, 384, 24 }, 15.0f, white);
        const double len = thumb.getTotalLength();
        if (len > 0) {
            auto a = wave.reduced(14).withTrimmedTop(30).withTrimmedBottom(28);
            glow(g, a.getCentre().toFloat(), 150.0f, violet.withAlpha(0.18f));
            g.setGradientFill(ColourGradient(white, 0.0f, (float) a.getY(), violet, 0.0f, (float) a.getCentreY(), false));
            thumb.drawChannels(g, a, 0, len, 1.0f);
            const int px = a.getX() + (int) (a.getWidth() * p.transport.getCurrentPosition() / len);
            g.setColour(violet.withAlpha(0.3f)); g.fillRect(px - 3, a.getY(), 8, a.getHeight());
            g.setColour(white); g.fillRect(px, a.getY(), 2, a.getHeight());
            box(g, { 440, 438, 164, 32 }, white);
            text(g, ru("Тяни в плейлист"), { 440, 438, 164, 32 }, 14.0f, bg, Justification::centred);
        }
        box(g, { 24, 496, 592, 228 }, card);
        text(g, ru("ИСТОРИЯ"), { 44, 506, 200, 26 }, 14.0f, grey);
        const auto h = p.getHistory();
        for (int i = 0; i < jmin(4, h.size()); ++i) {
            const auto& r = h.getReference(i);
            const int y = 540 + i * 45;
            if (r.f == shown) glow(g, { 47.0f, y + 22.0f }, 14.0f, violet);
            g.setColour(r.f == shown ? violet : grey.withAlpha(0.3f)); g.fillEllipse(42.0f, y + 17.0f, 10.0f, 10.0f);
            text(g, r.f.getFileNameWithoutExtension(), { 66, y, 360, 26 }, 15.0f, white);
            text(g, time(r.secs), { 66, y + 24, 100, 18 }, 12.0f, grey);
            text(g, String(r.bpm), { 434, y + 8, 60, 28 }, 14.0f, white, Justification::centred);
            text(g, pretty(r.key), { 500, y + 8, 100, 28 }, 14.0f, white, Justification::centred);
        }
    }
    void resized() override {
        folder.setBounds(520, 28, 96, 36);
        link.setBounds(44, 124, 450, 50);
        get.setBounds(522, 118, 76, 76);
        cookies.setBounds(390, 192, 104, 28);
        half.setBounds(122, 280, 28, 24); twice.setBounds(154, 280, 28, 24);
        play.setBounds(214, 438, 100, 32);
    }
    File rowAt(Point<int> pt) {
        const auto h = p.getHistory();
        const int i = (pt.y - 540) / 45;
        return pt.y >= 540 && i < jmin(4, h.size()) ? h[i].f : File();
    }
    void mouseUp(const MouseEvent& e) override {
        const auto f = rowAt(e.getPosition());
        if (! e.mouseWasDraggedSinceMouseDown() && f.existsAsFile()) p.load(f);
    }
    void mouseDrag(const MouseEvent& e) override {
        const auto at = e.getMouseDownPosition();
        const auto f = wave.contains(at) ? shown : rowAt(at);
        if (e.getDistanceFromDragStart() > 6 && f.existsAsFile())
            DragAndDropContainer::performExternalDragDropOfFiles({ f.getFullPathName() }, false, this);
    }
};
struct Window : AudioProcessorEditor {
    Proc& p; Editor inner;
    Window(Proc& pr) : AudioProcessorEditor(pr), p(pr), inner(pr) {
        addAndMakeVisible(inner);
        const int w = p.width;
        setResizable(true, true);
        setResizeLimits(448, 518, 1280, 1480);
        getConstrainer()->setFixedAspectRatio(640.0 / 740.0);
        setSize(w, roundToInt(w * 740.0 / 640.0));
    }
    void resized() override {
        inner.setTransform(AffineTransform::scale(getWidth() / 640.0f));
        p.width = getWidth();
    }
};
AudioProcessorEditor* Proc::createEditor() { return new Window(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
