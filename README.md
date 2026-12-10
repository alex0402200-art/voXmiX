# VoxMix (exe)

Mixer audio Windows: UI HTML (`UI/voXmiX_mixer.html`, tampil di WebView2) + mesin audio C++ JUCE.

## Struktur
- `UI/voXmiX_mixer.html` : tampilan (v8), ditanam ke dalam exe saat build
- `Source/Engine.h` : mesin audio (4 channel: trim, HPF, plugin tone, gate, EQ 3 band, comp, efek, pan, fader, master, meter)
- `Source/Main.cpp` : jendela, jembatan UI <-> C++, pilih perangkat, pindai + muat plugin VST3
- `CMakeLists.txt` : JUCE 8 diunduh otomatis saat build
- `.github/workflows/build.yml` : build exe di GitHub Actions

## Cara build
1. Buat repo baru di GitHub, unggah semua isi folder ini (termasuk folder `.github`).
2. Buka tab **Actions** > **build-exe** > **Run workflow** (atau cukup push ke `main`).
3. Setelah hijau, buka run-nya, unduh artifact **VoxMix-exe** (berisi `VoxMix.exe`).

Butuh WebView2 Runtime (sudah ada di Windows 11 dan Windows 10 terbaru).

## Cara pakai jalur musik (VB-Cable)
1. Di Windows, jadikan **CABLE Input** sebagai output default untuk aplikasi musik/YouTube.
2. Di VoxMix: gerigi > **Input musik** = CABLE Output. **Output** = speaker/headphone asli (jangan CABLE Input).
3. Pilih channel Musik > sumber > **VB-Cable**.

## Belum ada / perlu dites
- Tombol REC belum tersambung ke mesin native.
- Reverb/delay memakai algoritma JUCE, jadi suaranya agak beda dari versi browser.
- Latensi sangat rendah butuh driver ASIO (butuh ASIO SDK); WASAPI biasa sekitar 10 ms ke atas.
- Dua perangkat input berbeda (mic + CABLE) jalan di dua clock, jadi kadang ada klik kecil jika clock-nya melayang.
