# SNES SPC700 Player — Linux & Web

Player de músicas de Super Nintendo (`.spc`) que roda **nativamente no Linux** (sem Wine) e
**no navegador** (WebAssembly), inspirado no [SNES SPC700 Player](https://github.com/dgrfactory/spcplay)
para Windows da degrade-factory.

▶ **Versão online:** https://marcelo-mlv.github.io/spcplay/

Os dois alvos compartilham o mesmo código C++: o núcleo de emulação (SPC700 + S-DSP do
[snes_spc](https://github.com/libgme/game-music-emu) de blargg) e a interface em
[Dear ImGui](https://github.com/ocornut/imgui) sobre SDL2.

## Recursos

- Abrir arquivos `.spc` (diálogo, arrastar e soltar, linha de comando) e tags ID666 / xid6
- Play / pause / stop, anterior / próxima, barra de seek, tempo + fade definidos pela tag
- Modos: sequencial, repetir tudo, repetir faixa, aleatório, faixa única; modo infinito;
  pular após 3 s de silêncio
- Playlist com reordenação (botões ou arrastar), salvar/abrir `.m3u`, importa `.stk`/`.lst`
  do SPC700 Player do Windows
- **Mixer** com uma faixa por canal do DSP (medidor L/R, LED de key-on, instrumento, pitch, nota
  relativa, volume, echo, noise) e botões M (mute) / S (solo)
- Velocidade (tempo) e tom (em semitons + cents) **independentes**: como no SPC700 Player original,
  o tom é aplicado dentro do DSP (taxa de leitura das amostras), então mudar o tom não muda o
  andamento e vice-versa. Atalhos `[` / `]`
- Amplificação, volume, separação estéreo, liga/desliga echo
  e surround
- **Osciloscópio em tempo real**: onda do master (mono ou estéreo L/R) e de cada um dos 8 canais,
  com trigger estabilizado por cruzamento de zero + correlação (no estilo do
  [corrscope](https://github.com/corrscope/corrscope)), normalização por canal, janela e ganho
  ajustáveis, e "Big view" em tela cheia (tecla **V**). Clique num canal para mutar, Ctrl+clique
  para solo
- **Exportação** (página **Export**), do jeito que os vídeos de *oscilloscope deconstruction* são feitos:
  - vídeo MP4 com as ondas (master, canais, ou canais + master), 720p a 4K, 30/60 fps
  - áudio do master, de um canal, ou de todos os canais separados (stems)
- Interface em cartões: barra do player no topo, palco Osciloscópio/Mixer, navegação lateral
  (Library, Playlist, Export; Settings e Shortcuts à parte) e barra de status com os registradores
  globais do DSP. Clique com o botão do meio num controle volta ao valor padrão (como no Ableton)
- Atalhos de teclado do player original (página **Shortcuts**)
- Web: biblioteca com as músicas da pasta `songs/` + envio de arquivos locais (nada sai do navegador)

## Formatos de exportação

| Saída | Formato | Por quê |
|---|---|---|
| Vídeo | **MP4 (H.264 + AAC)** | Padrão aceito por YouTube e redes sociais e reproduzido em qualquer lugar. Na web, se o navegador não tiver H.264, usa VP9 + Opus dentro do MP4 |
| Áudio para editar / montar vídeo | **WAV** (16-bit, sem perda) | Melhor para corrscope, DAWs e editores de vídeo; os stems somam exatamente o master (sem echo) |
| Áudio sem perda e menor | **FLAC** (Linux) | Mesmo conteúdo do WAV com ~50% do tamanho |
| Áudio para ouvir / compartilhar | **MP3** (até 320 kbps) ou **Opus** (Linux) | Compatibilidade (MP3) ou melhor qualidade por bit (Opus) |

- Taxa de amostragem: 32 kHz é a taxa nativa do S-DSP do SNES (sem reamostragem); 44,1/48 kHz
  para editores de vídeo.
- Stems por canal ignoram mutes e echo (são o canal "seco", com o volume e o pan dele); o master
  inclui echo e respeita os canais mutados.
- Velocidade, tom, amplificação e echo seguem as configurações atuais do player.
- No Linux, FLAC/MP3/Opus/MP4 usam o `ffmpeg` (`sudo apt install ffmpeg`); WAV não precisa de nada.
  Na web tudo roda no navegador (WebCodecs para vídeo, [lamejs](https://github.com/zhuker/lamejs)
  para MP3); vários arquivos são baixados num `.zip`.

### Linha de comando (`spcplay-export`)

Para exportar em lote, sem interface:

```sh
# vídeo 1080p60 com os 8 canais + master
./build/spcplay-export "songs/Super Metroid (EMU).zophar/05 Brinstar Overgrown with Vegetation Area.spc" -o brinstar.mp4
# só o master, em 4K, janela de 25 ms, estéreo
./build/spcplay-export song.spc -o out.mp4 --layout master --size 3840x2160 --window 25 --stereo
# stems em WAV (master + ch1..ch8) e um canal em FLAC na taxa nativa
./build/spcplay-export song.spc -o "pasta/Song" --audio --stems
./build/spcplay-export song.spc -o canal3 --audio --channel 3 --format flac --rate 32000
```

Outras opções: `--fps`, `--gain`, `--no-normalize`, `--no-trigger`, `--line`, `--no-glow`,
`--no-labels`, `--no-title`, `--length SEG`, `--fade SEG`, `--speed`, `--transpose SEMITONS`, `--no-echo`,
`--mute 1,2`, `--format wav|flac|mp3|opus`, `--mono`.

## Compilar no Linux

Dependências: CMake ≥ 3.16, compilador C++17, SDL2 (`sudo apt install libsdl2-dev`).
Para diálogos de arquivo: `zenity` (GNOME) ou `kdialog` (KDE). Para exportar MP4/MP3/FLAC/Opus: `ffmpeg`.

```sh
cmake -B build -S .
cmake --build build -j
./build/spcplay "songs/F-Zero (EMU).zophar/09 Mute City.spc"
```

Instalar no sistema (binário + atalho no menu): `sudo cmake --install build`.

As configurações e a playlist ficam em `~/.config/spcplay/`.

## Compilar a versão web

Requer o [Emscripten](https://emscripten.org/docs/getting_started/downloads.html):

```sh
source ~/emsdk/emsdk_env.sh
./tools/build_web.sh
python3 -m http.server -d build-web/site 8000   # abra http://localhost:8000
```

Cada push na branch `main` publica o site no GitHub Pages pelo workflow
`.github/workflows/pages.yml`. Para adicionar músicas à biblioteca do site, coloque os
`.spc` em `songs/<Nome do jogo>/` — o `tools/gen_library.py` gera o índice automaticamente.

## Estrutura

| Pasta | Conteúdo |
|---|---|
| `core/` | `SpcPlayer` (emulação, captura por canal, resampler, fade, mute), osciloscópio (`scope.cpp`) e parser ID666 |
| `app/` | Interface ImGui, exportador (`exporter.cpp`: render offline + rasterizador de vídeo) e camada de plataforma |
| `tools/spc_export.cpp` | Exportador de linha de comando |
| `web/shell.html` | Página HTML que hospeda o WebAssembly (upload e drag & drop) |
| `third_party/` | snes_spc (LGPL 2.1, com um "tap" por canal no DSP) e Dear ImGui (MIT), com a fonte Roboto embutida |
| `web/vendor/` | lamejs (LGPL) e mp4-muxer (MIT), carregados só ao exportar na web |
| `original-windows/` | Binários originais do SPC700 Player para Windows (GPLv2) |
| `songs/` | Músicas de exemplo |

## Licença

GPL v2 (veja `LICENSE`). snes_spc é LGPL 2.1, Dear ImGui é MIT, Roboto é Apache 2.0,
lamejs é LGPL (baseado no [LAME](https://lame.sourceforge.net)), mp4-muxer é MIT.
As músicas em `songs/` pertencem aos seus respectivos detentores de direitos.
