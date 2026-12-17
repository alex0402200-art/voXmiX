# VoxMix (exe)

Mixer audio Windows: UI HTML (`UI/voXmiX_mixer.html`, tampil di WebView2) + mesin audio C++ JUCE.

## Struktur
- `UI/voXmiX_mixer.html` : tampilan (v8), ditanam ke dalam exe saat build
- `Source/Engine.h` : mesin audio (2 channel: Mic dan Musik; trim, HPF, plugin tone, gate, EQ 3 band + EQ 7 band, comp, efek, pan, fader, master, meter)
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

## Plugin VST3 (tone dan efek vokal)
- Pilihan plugin **satu untuk semua channel**: plugin tone (tombol +PG) dan plugin efek (menu Jenis efek). Yang berbeda per channel hanya knob dan tombol (gain, EQ, comp, gate, FX mix, on/off, dll).
- Di dalam mesin, tiap channel memegang salinan plugin-nya sendiri (plugin menyimpan keadaan audio, jadi satu instance tidak bisa dipakai dua sinyal). Setelan yang diubah di jendela plugin otomatis diteruskan ke semua salinan.
- Memilih efek bawaan (Reverb/Echo/...) otomatis melepas plugin efek. Plugin yang tidak mendukung stereo ditolak dengan pesan.
- Pergantian plugin aman terhadap klik cepat: pemuatan lama yang belum selesai dibatalkan.

## Belum ada / perlu dites
- Tombol REC belum tersambung ke mesin native.
- Reverb/delay memakai algoritma JUCE, jadi suaranya agak beda dari versi browser.
- Latensi sangat rendah butuh driver ASIO (butuh ASIO SDK); WASAPI biasa sekitar 10 ms ke atas.
- Dua perangkat input berbeda (mic + CABLE) jalan di dua clock, jadi kadang ada klik kecil jika clock-nya melayang.
