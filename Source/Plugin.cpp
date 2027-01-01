#include <juce_audio_utils/juce_audio_utils.h>
using namespace juce;
static String ru(const char* s) { return String::fromUTF8(s); }

struct Proc : AudioProcessor, private Thread {
    AudioFormatManager formats;
    AudioTransportSource transport;
    std::unique_ptr<AudioFormatReaderSource> source;
    CriticalSection lock;
    File file; String status = ru("Вставьте ссылку и нажмите «Скачать»"), url;
    std::atomic<bool> busy { false };

    Proc() : AudioProcessor(BusesProperties().withOutput("Out", AudioChannelSet::stereo(), true)), Thread("ytdlp")
    { formats.registerBasicFormats(); }
    ~Proc() override { stopThread(5000); transport.setSource(nullptr); }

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
        if (log.existsAsFile() && result.existsAsFile() && load(result))
            setStatus(ru("Готово. Перетащите волну в Playlist или Channel Rack"));
        else
            setStatus(ru("Не удалось скачать: ") + out.trim().getLastCharacters(200));
        busy = false;
    }

    void prepareToPlay(double sr, int n) override { transport.prepareToPlay(n, sr); }
    void releaseResources() override { transport.releaseResources(); }
    void processBlock(AudioBuffer<float>& b, MidiBuffer&) override {
        b.clear();
        transport.getNextAudioBlock(AudioSourceChannelInfo(b));
    }
    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "YTGrab"; }
    bool acceptsMidi() const override { return true; }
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

const Colour ink(0xff1b1e3a), panel(0xff272c55), paper(0xfff2f0ff), amber(0xffffc857), coral(0xffff5d73);

struct Editor : AudioProcessorEditor, private Timer {
    Proc& p;
    TextEditor link; TextButton get, play;
    AudioThumbnailCache cache { 2 };
    AudioThumbnail thumb;
    File shown;
    Rectangle<int> wave { 24, 128, 592, 150 };

    Editor(Proc& pr) : AudioProcessorEditor(pr), p(pr), thumb(256, pr.formats, cache) {
        link.setTextToShowWhenEmpty(ru("Ссылка на видео YouTube"), paper.withAlpha(0.45f));
        link.setFont(FontOptions(17.0f));
        link.setIndents(12, 11);
        link.setColour(TextEditor::backgroundColourId, panel);
        link.setColour(TextEditor::textColourId, paper);
        link.setColour(TextEditor::outlineColourId, Colours::transparentBlack);
        link.setColour(TextEditor::focusedOutlineColourId, amber);
        link.onReturnKey = [this] { p.download(link.getText().trim()); };
        get.setButtonText(ru("Скачать"));
        get.onClick = link.onReturnKey;
        get.setColour(TextButton::buttonColourId, coral);
        get.setColour(TextButton::textColourOffId, ink);
        play.onClick = [this] {
            if (p.transport.isPlaying()) p.transport.stop();
            else { if (p.transport.hasStreamFinished()) p.transport.setPosition(0); p.transport.start(); }
        };
        play.setColour(TextButton::buttonColourId, amber);
        play.setColour(TextButton::textColourOffId, ink);
        for (Component* c : { (Component*) &link, (Component*) &get, (Component*) &play }) addAndMakeVisible(c);
        wave = { 24, 128, 592, 150 };
        setSize(640, 360);
        startTimerHz(20);
    }
    void timerCallback() override {
        const auto f = p.getFile();
        if (f != shown) { shown = f; thumb.setSource(new FileInputSource(f)); }
        get.setEnabled(! p.busy);
        play.setEnabled(shown.existsAsFile());
        play.setButtonText(p.transport.isPlaying() ? ru("Пауза") : ru("Слушать"));
        repaint();
    }
    void paint(Graphics& g) override {
        g.fillAll(ink);
        g.setColour(paper);
        g.setFont(FontOptions(28.0f, Font::bold));
        g.drawText("YTGrab", 24, 16, 200, 36, Justification::centredLeft);
        g.setColour(panel);
        g.fillRoundedRectangle(wave.toFloat(), 14.0f);
        const double len = thumb.getTotalLength();
        if (len > 0) {
            const auto area = wave.reduced(12);
            const int x = area.getX() + (int) (area.getWidth() * p.transport.getCurrentPosition() / len);
            for (int i = area.getX(); i < area.getRight(); i += 5) {
                const double t = len * (i - area.getX()) / area.getWidth();
                float lo = 0, hi = 0;
                thumb.getApproximateMinMax(t, t + len * 5 / area.getWidth(), 0, lo, hi);
                const float h = jmax(3.0f, (hi - lo) * 0.5f * area.getHeight());
                g.setColour(i < x ? coral : amber);
                g.fillRoundedRectangle((float) i, area.getCentreY() - h / 2, 3.0f, h, 1.5f);
            }
        } else {
            g.setColour(paper.withAlpha(0.5f));
            g.setFont(FontOptions(16.0f));
            g.drawText(ru("Здесь появится ваш звук"), wave, Justification::centred);
        }
        g.setColour(paper.withAlpha(0.8f));
        g.setFont(FontOptions(14.0f));
        String dots = p.busy ? String::repeatedString(".", (int) (Time::getMillisecondCounter() / 400 % 4)) : String();
        g.drawFittedText(p.getStatus() + dots, 160, 296, 456, 44, Justification::centredLeft, 3);
        g.drawText(shown.getFileNameWithoutExtension(), 170, 20, 446, 30, Justification::centredRight);
    }
    void resized() override {
        link.setBounds(24, 68, 466, 44);
        get.setBounds(500, 68, 116, 44);
        play.setBounds(24, 296, 120, 44);
    }
    void mouseDrag(const MouseEvent& e) override {
        if (wave.contains(e.getMouseDownPosition()) && e.getDistanceFromDragStart() > 6 && shown.existsAsFile())
            DragAndDropContainer::performExternalDragDropOfFiles({ shown.getFullPathName() }, false, this);
    }
};
AudioProcessorEditor* Proc::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
