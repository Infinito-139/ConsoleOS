# ConsoleOS

Sistema bare-metal multi-console para **Raspberry Pi 3 Model B** (ARM32), construído sobre a base do **ArcadeOS** / **Circle** (`circle-stdlib`), com cores **libretro** carregados dinamicamente do cartão SD (`SD:/cores/*.core`).

## Status — v0.1

### Cores validados em hardware real (Raspberry Pi 3 Model B)
| Sistema | Pasta de ROMs | Core | Observações |
| --- | --- | --- | --- |
| Atari 2600 | `SD:/roms/atari2600/` | `stella2014.core` | Vídeo e áudio 100% |
| Game Boy / Color | `SD:/roms/gb/` · `SD:/roms/gbc/` | `gambatte.core` | Vídeo, áudio e pitch 100% |
| Super Nintendo | `SD:/roms/snes/` | `snes9x2010.core` | Vídeo, áudio (sem estalos) e velocidade 100% |
| Nintendo NES | `SD:/roms/nes/` | `nestopia.core` | Vídeo e áudio 100% (FDS: `disksys.rom` em `SD:/bios/`) |
| Game Boy Advance | `SD:/roms/gba/` | `mgba.core` | Vídeo, áudio e velocidade 100% (BIOS HLE embutida) |
| Mega Drive / SMS / 32X / Sega CD | `SD:/roms/megadrive/` · `sms/` · `sega32x/` · `segacd/` | `picodrive.core` | Proporção 4:3, vídeo, áudio e velocidade 100% |
| PlayStation 1 | `SD:/roms/psx/` | `pcsx_rearmed.core` | Dynarec ARM32 `ari64` + GPU/GTE NEON + `.chd` (`libchdr`), saves e troca de disco |

### Experimental
| Sistema | Pasta de ROMs | Core | Status |
| --- | --- | --- | --- |
| Nintendo 64 | `SD:/roms/n64/` | `mupen64plus.core` | `parallel-n64` + dynarec ARM32 + `angrylion` em software puro (Cores 0/2/3): **~17 FPS** em Super Mario 64 (`52°C`). Sem OpenGL/GLES2 no bare-metal. |

## Recursos principais
- **Arquitetura modular (`COSC` v1):** cores ficam fora do kernel em `SD:/cores/*.core` (kernel de apenas ~960 KB), carregados em arena RWX alinhada a 1 MB via `tools/pack_core.py`.
- **Seleção automática por pasta:** `SD:/roms/<sistema>/` seleciona o core automaticamente (`consoleos/retro/system_registry.cpp`).
- **Áudio 48 kHz com Dynamic Rate Control (DRC):** reamostrador linear Q16 livre de overflow com ajuste fino automático (±1,2%) e pré-preenchimento de 50% da fila para eliminar estalos e *underruns*.
- **Saves automáticos:**
  - Save RAM `.srm` automático em `SD:/saves/<jogo_ou_m3u>.srm` (carregado ao iniciar e salvo em `RESET`, `QUIT` e troca de disco).
  - No PS1 (`pcsx_rearmed`), Memory Card 1 é por jogo/playlist (`.srm`) e Memory Card 2 é compartilhado entre todos os jogos (`SD:/saves/pcsx-card2.mcd`).
- **Suporte multi-disco (`.m3u`):**
  - Tela **`SELECT DISC`** antes de iniciar jogos `.m3u` com 2+ discos.
  - Opção **`SWAP DISC (X/Y)`** no menu de pausa (`ejetar → trocar índice → fechar bandeja`).
  - `_gettimeofday()` real para fechamento correto da tampa virtual do CD no PS1.
- **Multicore (Pi 3B):** `CVideoWorker` no Core 1 (blit HDMI + VSync) e pool lock-free `RunParallel()` nos Cores 2 e 3.
- **Diagnóstico IRQ-safe:** `CPanicScreenDevice` desenha exceções direto no framebuffer sem mailbox/VSync.

## Estrutura no cartão SD
```text
SD:/
├── kernel8-32.img
├── config.txt
├── consoleos.cfg
├── bios/          # BIOS opcionais/necessárias (PS1, Sega CD, FDS, GBA)
├── cores/         # stella2014.core, gambatte.core, snes9x2010.core, nestopia.core, mgba.core, picodrive.core, pcsx_rearmed.core
├── roms/
│   ├── atari2600/
│   ├── gb/
│   ├── gbc/
│   ├── gba/
│   ├── nes/
│   ├── snes/
│   ├── megadrive/
│   ├── sms/
│   ├── sega32x/
│   ├── segacd/
│   ├── psx/
│   └── n64/
├── saves/         # .srm e pcsx-card2.mcd
└── thumbnails/
```

## Como compilar
Requer toolchain `arm-none-eabi-gcc` e `circle-stdlib` configurados no mesmo diretório pai do repositório.

### Kernel
```bash
cd consoleos
make -j$(nproc)
```

### Cores (`.core`)
Cada core possui seu makefile em `cores/<core>.mk`:
```bash
cd cores
make -f pcsx_rearmed.mk -j$(nproc)
python3 ../tools/pack_core.py build/pcsx_rearmed.core ../release/ConsoleOS-v0.1/cores/pcsx_rearmed.core
```

## Créditos
- Baseado em **ArcadeOS** e **Circle** (`circle-stdlib`).
- Cores emuladores: **libretro** (`stella2014`, `gambatte`, `snes9x2010`, `nestopia`, `mgba`, `picodrive`, `pcsx_rearmed`, `parallel-n64`).
