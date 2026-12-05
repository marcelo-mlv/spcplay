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
- Indicadores dos 8 canais do DSP (nível L/R, volume, instrumento, pitch, nota relativa, echo,
  noise) e mute / solo por canal
- Velocidade (tempo), pitch, amplificação, volume, separação estéreo, liga/desliga echo
  e surround
- Atalhos de teclado do player original (aba **Keys**)
- Web: biblioteca com as músicas da pasta `songs/` + envio de arquivos locais (nada sai do navegador)

## Compilar no Linux

Dependências: CMake ≥ 3.16, compilador C++17, SDL2 (`sudo apt install libsdl2-dev`).
Para diálogos de arquivo: `zenity` (GNOME) ou `kdialog` (KDE).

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
| `core/` | `SpcPlayer` (emulação, resampler de pitch, fade, mute, indicadores) e parser ID666 |
| `app/` | Interface ImGui + camada de plataforma (`platform_native.cpp` / `platform_web.cpp`) |
| `web/shell.html` | Página HTML que hospeda o WebAssembly (upload e drag & drop) |
| `third_party/` | snes_spc (LGPL 2.1) e Dear ImGui (MIT), com a fonte Roboto embutida |
| `original-windows/` | Binários originais do SPC700 Player para Windows (GPLv2) |
| `songs/` | Músicas de exemplo |

## Licença

GPL v2 (veja `LICENSE`). snes_spc é LGPL 2.1, Dear ImGui é MIT, Roboto é Apache 2.0.
As músicas em `songs/` pertencem aos seus respectivos detentores de direitos.
