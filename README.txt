YTGrab — VST3 для FL Studio (Windows 64-bit)

1. СБОРКА (ничего устанавливать не нужно)
- Создайте репозиторий на github.com и загрузите в него всё содержимое этой папки,
  включая папку .github.
- Вкладка Actions → Build VST3 → дождитесь зелёной галочки.
- Скачайте артефакт YTGrab-VST3 и скопируйте YTGrab.vst3 в
  C:\Program Files\Common Files\VST3

2. ИНСТРУМЕНТЫ
Нажмите Win+R, введите %APPDATA%, создайте папку YTGrab и положите туда:
- yt-dlp.exe    https://github.com/yt-dlp/yt-dlp/releases
- ffmpeg.exe и ffprobe.exe    https://github.com/yt-dlp/FFmpeg-Builds/releases
- deno.exe    https://github.com/denoland/deno/releases

3. FL STUDIO
Options → Manage plugins → Find installed plugins. Добавьте YTGrab в свободный слот микшера,
вставьте ссылку, нажмите «Скачать», затем перетащите волну в Playlist.

MP3 сохраняются в «Музыка\YTGrab».
Если скачивание перестало работать, обновите yt-dlp.exe.
Скачивайте только то, на что у вас есть права: правила YouTube ограничивают загрузку.
