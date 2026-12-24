# AGENTS.md (coding/)

Firmware for the IAQ prototype: ESP32-WROOM-32 + SCD41 (CO2/T/RH) + 0.96" OLED (SSD1306/SH1106) on one I2C bus.
PlatformIO project, framework ESP-IDF 6.0.1, C. Hardware is [Tham khảo] only (not locked in `../decisions.md`).
The root `../AGENTS.md` still applies (language, sources, privacy, git, file approval rules).

## Token budget: read only what you need
- Never browse or list the whole folder recursively. Use the file map below and open only the files the task touches.
- Never read: `.pio/` (build output, thousands of files), `.vscode/`, `include/README`, `lib/README`, `test/README`.
- `sdkconfig.esp32dev` is ~2500 lines: never read it whole; search for the `CONFIG_...` key you need.
- ESP-IDF sources live in `C:\Users\ADMIN88\.platformio\packages\framework-espidf`: search a specific header/symbol only (e.g. `components/esp_driver_i2c/include/driver/i2c_master.h`), never browse it.
- Datasheets are in `../references/datasheet/`. Read single pages, not whole PDFs. Prefer facts already cited in `../notes/week-05/`.
- Start with `src/config/app_config.h`: it explains every tunable parameter and the wiring.

## File map (src/)
| File | Read when the task is about |
|---|---|
| `src/CMakeLists.txt` | component sources, include dirs and `PRIV_REQUIRES` |
| `src/config/app_config.h` | pins, I2C speed, timeouts, SCD41 mode/offset/ASC/FRC, OLED contrast/offset, PMS7003, NIGHT 8h, chart, CSV |
| `src/drivers/i2c_bus.c/.h` | bus creation, device add, scan, bus clear |
| `src/drivers/scd41.c/.h` | SCD41 commands, CRC, conversions |
| `src/drivers/pms7003.c/.h` | PMS7003 UART2 RX task, 32-byte frame parser, warm-up, 5 s average |
| `src/drivers/ssd1306.c/.h` | OLED init, page-mode flush, column offset, pixels, text |
| `src/drivers/font5x7.h` | glyph table only; do not read unless editing glyphs |
| `src/drivers/button.c/.h` | BOOT button (GPIO0) click/hold detection |
| `src/services/ui.c/.h` | screen layout (3 pages), CO2 level labels, chart, tag, FRC countdown |
| `src/services/webserial.c/.h` | UART0 RX task, command queue, JSON `@{...}` TX helpers |
| `src/app/main.c` | boot sequence, button polling, 20 ms FreeRTOS scheduler loop |
| `src/app/sensor_mgr.c/.h` | sensor init, CO2/PM polling, I2C error recovery, FRC, soft reset, mode switch |
| `src/app/lab_mgr.c/.h` | active lab session state, elapsed timer, overnight 8-hour reset schedule |
| `src/app/cmd_handler.c/.h` | Web Serial command parser and dispatcher (`PING`, `STATUS`, `LAB`, `MARK`, `MODE`, `FRC`, `RESET`) |
| `platformio.ini`, `CMakeLists.txt` | build environment (rarely needed) |

Design background (read only if needed): `../notes/week-05/esp32-scd41-oled-connection-simulation.md`, `../notes/week-05/oled-sh1106-addressing-bugfix.md`.

## Build
- Compile only: `C:\Users\ADMIN88\.platformio\penv\Scripts\pio.exe run -d F:\tran-thai-bao\iaq\coding`
- Filter output to save tokens: pipe through `Select-String -Pattern "warning|error|SUCCESS|FAILED"`.
- Never run `-t upload`, `-t monitor` with flashing, or any flash/erase command.
- The "Flash memory size mismatch (4MB vs 2MB)" warning comes from `sdkconfig.esp32dev`; known, not caused by app code.

## Code rules
- Keep all tunables in `app_config.h`, each with a comment saying what it changes and what to measure.
- Cite datasheet table/page in comments for command codes and timings.
- SCD41: `i2c_master_transmit` -> wait exec time -> `i2c_master_receive`; never `i2c_master_transmit_receive`. FreeRTOS tick is 10 ms: waits < 20 ms use `esp_rom_delay_us`.
- OLED: page addressing only (works on SSD1306 and SH1106); no `0x21`/`0x22`.
- Display strings: ASCII 0x20-0x7E only; max 21 chars (scale 1) or 10 chars (scale 2) per line.
- Build after every code change and report warnings.
