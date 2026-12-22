# QF-Preflight: Linux verification

Фактические результаты Linux-проверки patch stack 0001-0006. Статусы: PASS / FAIL / SANITIZER / CRASH / TIMEOUT /
N/A / NOT TESTED. Если дефект не воспроизвёлся, это не доказательство его отсутствия: так и пишется, с числом
итераций.

Санитизация: пути, имена пользователя и хоста убраны. Сырые логи, архивы результатов и бинарные файлы в Git не
входят.

## 0. Объект и окружение

| | |
|---|---|
| QuickFIX | `2ce8a60667d95a55cdc57a210f165e19cb757126` (v1.16.0), архив SHA-256 `b912d0d3...5777`, совпадает с `MANIFEST.txt` |
| Комплект | ветка `research/quickfix-cross-platform`: первичный прогон на `b087e92`, повторная проверка на ветке с исправлениями комплекта (раздел 2) |
| FaultHex | релиз `v0.1.0-alpha.1` = `fc3e5eee3092`, `main` (M0.8) = `d83906aa60b5` |
| ОС | Arch Linux, ядро 7.3.9, x86_64 |
| Компиляторы | GCC 16.2.1, Clang 23.1.7 (compiler-rt 23.1.7) |
| Прочее | CMake 4.5.2, Ninja, glibc 2.44, OpenSSL 4.1.1 |
| Изоляция | `QFP_NETNS=1`: каждый шаг в `unshare -rn`, только loopback |
| ASLR | `QFP_NO_ASLR` не понадобился: TSan стартует без него |

Целостность:

- `verify_pin.sh --git`: архив совпадает с `git checkout` pinned-коммита, включая symlink-и `src/python3`.
- `prepare_sources.sh`: все 6 патчей применяются; суммы деревьев A, B, C совпадают с `MANIFEST.txt`.
- `patches/SHA256SUMS` и сумма `series` совпадают. Содержимое патчей не менялось.
- `scan_package.sh`: чисто.

## 1. Как получены данные

| Прогон | Что | Источник выводов |
|---|---|---|
| Первичный, 2026-12-21, `b087e92` | `run_all.sh --with-ssl` целиком, включая FaultHex. Исходный комплект не собрал 6 сборок ASan/UBSan и не запустил матрицу (раздел 2); оба места исправлены в отдельной копии, недостающие сборки и матрица выполнены ею | раздел 8 (FaultHex), счётчики TSan FaultHex, диагностические эксперименты (QF-01a под ASan, strace, ABI) |
| Повторный, 2026-12-22, ветка с исправлениями | `run_all.sh --skip-faulthex --with-ssl` на чистом рабочем каталоге: pin, подготовка A/B/C, 16 сборок, матрица 35 шагов x 15 сборок; затем `qf06_mutation.sh` | раздел 3 (матрица), разделы 4-6 (сверены с первичным: совпадают, кроме отмеченного), раздел 7 (QF-06) |

FaultHex в повторном прогоне не перезапускался: `faulthex_compat.sh` не использует ни `tests/`, ни `run_matrix.sh`,
то есть ни одно изменение ветки его не затрагивает. Его результаты взяты из первичного прогона.

Каждая сборка прогнана один раз (`--repeat 1`). «Не воспроизведён» значит «за 1 прогон в указанной конфигурации».

## 2. Исправления комплекта

Оба дефекта найдены на Linux и исправлены в этой ветке отдельными коммитами. Gate не ослаблялся: suppressions,
ignorelist, `-fno-sanitize` и `halt_on_error=0` в gate не добавлялись.

| Где | Симптом | Причина | Исправление |
|---|---|---|---|
| `tests/CMakeLists.txt` | все 6 сборок `clang-asan-ubsan` и `clang-ubsan-collect`: BUILD-FAILED, `undefined reference to __ubsan_vptr_type_cache` | Clang 23 не включает `vptr` в `-fsanitize=undefined`; компиляция шла с явным `vptr`, линковка без него | `-fsanitize=address,undefined,vptr` и при линковке |
| `scripts/run_matrix.sh` | скрипт молча завершается с кодом 1, не запустив ни одного шага | поиск сборок `[[ -x ... ]] && echo` последней командой цикла; если последний каталог (`C-gcc-ssl-compile`) без харнеса, цикл возвращает 1 и `set -euo pipefail` завершает скрипт | `if [[ -x ... ]]; then echo; fi` |

Попутное наблюдение по Clang 23: `-fno-sanitize-recover=undefined` больше не делает `vptr` невосстановимым (проверено
на отдельном примере: два отчёта подряд при `halt_on_error=0`). Gate останавливается на первом vptr только благодаря
`UBSAN_OPTIONS=halt_on_error=1`. Эта переменная задана и в комплекте, и в test preset FaultHex.

## 3. Матрица

Повторная проверка 2026-12-22 из ветки, `QFP_NETNS=1`, по одному прогону на сборку. Сборки: `asan` =
`clang-asan-ubsan` (gate), `collect` = `clang-ubsan-collect`.

Сводка по шагам (N/A - шаг `threaded repro_qf07 20 300`, только Windows):

| build | PASS | FAIL | SANITIZER | CRASH | TIMEOUT | N/A | seconds |
|---|---|---|---|---|---|---|---|
| A-gcc-release | 16 | 16 | 0 | 1 | 1 | 1 | 1228 |
| B-gcc-release | 21 | 13 | 0 | 0 | 0 | 1 | 321 |
| C-gcc-release | 34 | 0 | 0 | 0 | 0 | 1 | 310 |
| A-clang-release | 16 | 16 | 0 | 2 | 0 | 1 | 634 |
| B-clang-release | 21 | 13 | 0 | 0 | 0 | 1 | 320 |
| C-clang-release | 34 | 0 | 0 | 0 | 0 | 1 | 313 |
| A-clang-asan-ubsan | 2 | 8 | 24 | 0 | 0 | 1 | 663 |
| B-clang-asan-ubsan | 4 | 6 | 24 | 0 | 0 | 1 | 313 |
| C-clang-asan-ubsan | 10 | 0 | 24 | 0 | 0 | 1 | 285 |
| A-clang-ubsan-collect | 2 | 8 | 24 | 0 | 0 | 1 | 976 |
| B-clang-ubsan-collect | 4 | 6 | 24 | 0 | 0 | 1 | 596 |
| C-clang-ubsan-collect | 10 | 0 | 24 | 0 | 0 | 1 | 599 |
| A-clang-tsan | 2 | 5 | 27 | 0 | 0 | 1 | 390 |
| B-clang-tsan | 4 | 7 | 23 | 0 | 0 | 1 | 629 |
| C-clang-tsan | 10 | 0 | 24 | 0 | 0 | 1 | 609 |

Во всех пяти сборках C нет ни одной проверки FAIL, ни одного CRASH или TIMEOUT. Проверок PASS в C: 187 из 187
(плюс 6 N/A) в Release, collect и TSan; в gate 65 (плюс 4 N/A). Статус SANITIZER в C означает только отчёты, отнесённые
в разделе 5: vptr QF-02 (все 24 шага с сессией), TSan QF-01b/c/d и QF-10, LSan деманглера в collect.

Матрица по шагам. Ячейка: статус шага, пройдено/всего проверок, `naN` - число N/A, в скобках упавшие проверки, в
квадратных скобках вид отчёта санитайзера. В gate `SANITIZER 0/0` значит останов на первом vptr-отчёте QF-02 до
первой проверки:

| step | A-gcc-release | B-gcc-release | C-gcc-release | A-clang-release | B-clang-release | C-clang-release | A-clang-asan-ubsan | B-clang-asan-ubsan | C-clang-asan-ubsan | A-clang-ubsan-collect | B-clang-ubsan-collect | C-clang-ubsan-collect | A-clang-tsan | B-clang-tsan | C-clang-tsan |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| socket_repro_qf01a_3000 | CRASH 1/1 | PASS 3/3 | PASS 3/3 | CRASH 1/1 | PASS 3/3 | PASS 3/3 | PASS 3/3 | PASS 3/3 | PASS 3/3 | PASS 3/3 | PASS 3/3 | PASS 3/3 | PASS 3/3 | PASS 3/3 | PASS 3/3 |
| threaded_repro_qf07_500_0 | FAIL 0/1 (no_listener_left_after_early_stop) | PASS 1/1 | PASS 1/1 | FAIL 0/1 (no_listener_left_after_early_stop) | PASS 1/1 | PASS 1/1 | FAIL 0/1 (no_listener_left_after_early_stop) | PASS 1/1 | PASS 1/1 | FAIL 0/1 (no_listener_left_after_early_stop) | PASS 1/1 | PASS 1/1 | SANITIZER 1/1 [tsan] | PASS 1/1 | PASS 1/1 |
| threaded_repro_qf07_20_300 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 | N/A 0/0 na1 |
| socket_repro_qf03 | FAIL 2/3 (no_inaddr_any_requested) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 | FAIL 2/3 (no_inaddr_any_requested) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 | FAIL 2/3 (no_inaddr_any_requested) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 | FAIL 2/3 (no_inaddr_any_requested) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 | FAIL 2/3 (no_inaddr_any_requested) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 |
| threaded_repro_qf03 | FAIL 2/3 (no_inaddr_any_requested) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 | FAIL 2/3 (no_inaddr_any_requested) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 | FAIL 1/3 (no_inaddr_any_requested, no_listeners_after_shutdown) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 | FAIL 1/3 (no_inaddr_any_requested, no_listeners_after_shutdown) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 | SANITIZER 2/3 [tsan] (no_inaddr_any_requested) | FAIL 2/3 (no_inaddr_any_requested) | PASS 3/3 |
| socket_config_validation | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 |
| threaded_config_validation | FAIL 0/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted, no_listeners_after_shutdown) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 | FAIL 0/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted, no_listeners_after_shutdown) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 | FAIL 0/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted, no_listeners_after_shutdown) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 | FAIL 0/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted, no_listeners_after_shutdown) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 | SANITIZER 1/12 [tsan] (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | FAIL 1/12 (loopback_accepted, empty_rejected, zero_rejected, short_form_rejected, octal_form_rejected, hostname_rejected, out_of_range_rejected, ipv6_rejected, conflict_same_port_rejected, same_address_same_port_accepted, different_ports_accepted) | PASS 12/12 |
| socket_r1_repeat_20 | PASS 2/2 | PASS 2/2 | PASS 2/2 | PASS 2/2 | PASS 2/2 | PASS 2/2 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 2/2 [lsan,ubsan] | SANITIZER 2/2 [lsan,ubsan] | SANITIZER 2/2 [lsan,ubsan] | SANITIZER 2/2 [tsan] | SANITIZER 2/2 [tsan] | SANITIZER 2/2 [tsan] |
| threaded_r1_repeat_20 | FAIL 1/2 (no_listeners_after_shutdown) | PASS 2/2 | PASS 2/2 | FAIL 1/2 (no_listeners_after_shutdown) | PASS 2/2 | PASS 2/2 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 1/2 [lsan,ubsan] (no_listeners_after_shutdown) | SANITIZER 2/2 [lsan,ubsan] | SANITIZER 2/2 [lsan,ubsan] | SANITIZER 2/2 [tsan] | SANITIZER 2/2 [tsan] | SANITIZER 2/2 [tsan] |
| socket_r2_stop_active_0 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [tsan] | SANITIZER 5/5 [tsan] | SANITIZER 5/5 [tsan] |
| threaded_r2_stop_active_0 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [tsan] | SANITIZER 5/5 [tsan] | SANITIZER 5/5 [tsan] |
| socket_r2_stop_active_1 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [tsan] | SANITIZER 5/5 [tsan] | SANITIZER 5/5 [tsan] |
| threaded_r2_stop_active_1 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [lsan,ubsan] | SANITIZER 5/5 [tsan] | SANITIZER 5/5 [tsan] | SANITIZER 5/5 [tsan] |
| socket_r3_stop_early_200 | TIMEOUT 1/1 na1 | PASS 3/3 na1 | PASS 3/3 na1 | CRASH 1/1 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 | PASS 3/3 na1 |
| threaded_r3_stop_early_200 | FAIL 0/2 na2 (stop_right_after_start, no_listeners_after_shutdown) | PASS 2/2 na2 | PASS 2/2 na2 | FAIL 0/2 na2 (stop_right_after_start, no_listeners_after_shutdown) | PASS 2/2 na2 | PASS 2/2 na2 | FAIL 0/2 na2 (stop_right_after_start, no_listeners_after_shutdown) | PASS 2/2 na2 | PASS 2/2 na2 | FAIL 0/2 na2 (stop_right_after_start, no_listeners_after_shutdown) | PASS 2/2 na2 | PASS 2/2 na2 | SANITIZER 2/2 na2 [tsan] | PASS 2/2 na2 | PASS 2/2 na2 |
| socket_r5_rebind | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [tsan] | SANITIZER 4/4 [tsan] | SANITIZER 4/4 [tsan] |
| threaded_r5_rebind | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [tsan] | SANITIZER 4/4 [tsan] | SANITIZER 4/4 [tsan] |
| socket_r6_loopback | FAIL 3/4 na1 (quickfix_requested_loopback_itself) | FAIL 3/4 na1 (quickfix_requested_loopback_itself) | PASS 4/4 na1 | FAIL 3/4 na1 (quickfix_requested_loopback_itself) | FAIL 3/4 na1 (quickfix_requested_loopback_itself) | PASS 4/4 na1 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 3/4 na1 [lsan,ubsan] (quickfix_requested_loopback_itself) | SANITIZER 3/4 na1 [lsan,ubsan] (quickfix_requested_loopback_itself) | SANITIZER 4/4 na1 [lsan,ubsan] | SANITIZER 3/4 na1 [tsan] (quickfix_requested_loopback_itself) | SANITIZER 3/4 na1 [tsan] (quickfix_requested_loopback_itself) | SANITIZER 4/4 na1 [tsan] |
| threaded_r6_loopback | FAIL 3/4 na1 (quickfix_requested_loopback_itself) | FAIL 3/4 na1 (quickfix_requested_loopback_itself) | PASS 4/4 na1 | FAIL 3/4 na1 (quickfix_requested_loopback_itself) | FAIL 3/4 na1 (quickfix_requested_loopback_itself) | PASS 4/4 na1 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 3/4 na1 [lsan,ubsan] (quickfix_requested_loopback_itself) | SANITIZER 3/4 na1 [lsan,ubsan] (quickfix_requested_loopback_itself) | SANITIZER 4/4 na1 [lsan,ubsan] | SANITIZER 3/4 na1 [tsan] (quickfix_requested_loopback_itself) | SANITIZER 3/4 na1 [tsan] (quickfix_requested_loopback_itself) | SANITIZER 4/4 na1 [tsan] |
| socket_r7_second_bind | FAIL 6/7 (rejected_start_leaves_no_socket) | FAIL 6/7 (rejected_start_leaves_no_socket) | PASS 7/7 | FAIL 6/7 (rejected_start_leaves_no_socket) | FAIL 6/7 (rejected_start_leaves_no_socket) | PASS 7/7 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 6/7 [lsan,ubsan] (rejected_start_leaves_no_socket) | SANITIZER 6/7 [lsan,ubsan] (rejected_start_leaves_no_socket) | SANITIZER 7/7 [lsan,ubsan] | SANITIZER 6/7 [tsan] (rejected_start_leaves_no_socket) | SANITIZER 6/7 [tsan] (rejected_start_leaves_no_socket) | SANITIZER 7/7 [tsan] |
| threaded_r7_second_bind | FAIL 6/7 (rejected_start_leaves_no_socket) | FAIL 6/7 (rejected_start_leaves_no_socket) | PASS 7/7 | FAIL 6/7 (rejected_start_leaves_no_socket) | FAIL 6/7 (rejected_start_leaves_no_socket) | PASS 7/7 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 6/7 [lsan,ubsan] (rejected_start_leaves_no_socket) | SANITIZER 6/7 [lsan,ubsan] (rejected_start_leaves_no_socket) | SANITIZER 7/7 [lsan,ubsan] | SANITIZER 6/7 [tsan] (rejected_start_leaves_no_socket) | SANITIZER 6/7 [tsan] (rejected_start_leaves_no_socket) | SANITIZER 7/7 [tsan] |
| socket_r8_resend | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [tsan] | SANITIZER 6/6 [tsan] | SANITIZER 6/6 [tsan] |
| threaded_r8_resend | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [tsan] | SANITIZER 6/6 [tsan] | SANITIZER 6/6 [tsan] |
| socket_r9_filestore | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 9/9 [lsan,ubsan] | SANITIZER 9/9 [lsan,ubsan] | SANITIZER 9/9 [lsan,ubsan] | SANITIZER 9/9 [tsan] | SANITIZER 9/9 [tsan] | SANITIZER 9/9 [tsan] |
| threaded_r9_filestore | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 9/9 [lsan,ubsan] | SANITIZER 9/9 [lsan,ubsan] | SANITIZER 9/9 [lsan,ubsan] | SANITIZER 9/9 [tsan] | SANITIZER 9/9 [tsan] | SANITIZER 9/9 [tsan] |
| socket_partial_init | FAIL 6/7 (no_socket_left_from_failed_start) | FAIL 6/7 (no_socket_left_from_failed_start) | PASS 7/7 | FAIL 6/7 (no_socket_left_from_failed_start) | FAIL 6/7 (no_socket_left_from_failed_start) | PASS 7/7 | SANITIZER 4/5 [ubsan] (no_socket_left_from_failed_start) | SANITIZER 4/5 [ubsan] (no_socket_left_from_failed_start) | SANITIZER 5/5 [ubsan] | SANITIZER 6/7 [lsan,ubsan] (no_socket_left_from_failed_start) | SANITIZER 6/7 [lsan,ubsan] (no_socket_left_from_failed_start) | SANITIZER 7/7 [lsan,ubsan] | SANITIZER 6/7 [tsan] (no_socket_left_from_failed_start) | SANITIZER 6/7 [tsan] (no_socket_left_from_failed_start) | SANITIZER 7/7 [tsan] |
| threaded_partial_init | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | PASS 7/7 | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | PASS 7/7 | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | SANITIZER 5/5 [ubsan] | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | SANITIZER 7/7 [lsan,ubsan] | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | FAIL 2/6 (first_listener_closed_after_failed_start, no_socket_left_from_failed_start, retry_start_after_failure, no_listeners_after_shutdown) | SANITIZER 7/7 [tsan] |
| socket_partial_init_exception | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 | SANITIZER 1/6 [lsan] (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | SANITIZER 1/6 [lsan] (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 | SANITIZER 1/6 [lsan] (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | SANITIZER 1/6 [lsan] (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 |
| threaded_partial_init_exception | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | FAIL 1/6 (first_listener_closed_after_exception, no_socket_left_after_exception, retry_fails_the_same_way, first_listener_closed_after_retry, no_listeners_after_shutdown) | PASS 6/6 |
| socket_client_disconnect | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | SANITIZER 2/2 [ubsan] | SANITIZER 2/2 [ubsan] | SANITIZER 2/2 [ubsan] | SANITIZER 10/10 [lsan,ubsan] | SANITIZER 10/10 [lsan,ubsan] | SANITIZER 10/10 [lsan,ubsan] | SANITIZER 10/10 [tsan] | SANITIZER 10/10 [tsan] | SANITIZER 10/10 [tsan] |
| threaded_client_disconnect | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | SANITIZER 2/2 [ubsan] | SANITIZER 2/2 [ubsan] | SANITIZER 2/2 [ubsan] | SANITIZER 10/10 [lsan,ubsan] | SANITIZER 10/10 [lsan,ubsan] | SANITIZER 10/10 [lsan,ubsan] | SANITIZER 10/10 [tsan] | SANITIZER 10/10 [tsan] | SANITIZER 10/10 [tsan] |
| socket_resource_stability_20 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [tsan] | SANITIZER 6/6 [tsan] | SANITIZER 6/6 [tsan] |
| threaded_resource_stability_20 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [lsan,ubsan] | SANITIZER 6/6 [tsan] | SANITIZER 6/6 [tsan] | SANITIZER 6/6 [tsan] |
| socket_vptr_probe | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [lsan,ubsan] | SANITIZER 4/4 [tsan] | SANITIZER 4/4 [tsan] | SANITIZER 4/4 [tsan] |
| socket_double_close_5 | FAIL 1/2 (no_close_on_closed_handle) | FAIL 1/2 (no_close_on_closed_handle) | PASS 2/2 | FAIL 1/2 (no_close_on_closed_handle) | FAIL 1/2 (no_close_on_closed_handle) | PASS 2/2 | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 0/0 [ubsan] | SANITIZER 1/2 [lsan,ubsan] (no_close_on_closed_handle) | SANITIZER 1/2 [lsan,ubsan] (no_close_on_closed_handle) | SANITIZER 2/2 [lsan,ubsan] | SANITIZER 1/2 [tsan] (no_close_on_closed_handle) | SANITIZER 1/2 [tsan] (no_close_on_closed_handle) | SANITIZER 2/2 [tsan] |

Отличия от первичного прогона (2026-12-21, та же матрица до исправлений комплекта): 4 ячейки, все в варианте A.

| Шаг | Сборка | Первичный | Повторный | Объяснение |
|---|---|---|---|---|
| `socket r3_stop_early 200` | A-gcc-release | CRASH | **TIMEOUT** (600 с) | после первой проверки процесс завис. Повторено 38 раз (8 без netns, 30 в netns): 38 из 38 SIGSEGV, зависание не повторилось, стек снять не удалось. Вероятная причина: тот же QF-01a, обход освобождённого `std::map` с испорченными указателями может зациклиться. Это гипотеза, не подтверждена. В B и C шаг PASS |
| `socket r3_stop_early 200` | A-clang-release | CRASH до первой проверки | CRASH после первой проверки | QF-01a, момент краша зависит от тайминга |
| `threaded repro_qf03` | A asan, A collect | FAIL 2/3 | FAIL 1/3 (+`no_listeners_after_shutdown`) | дополнительно сработала утечка listener-а QF-07, зависит от тайминга |

Проверки QF-06 переименованы (раздел 7); на статусы ячеек это не повлияло.

## 4. Варианты A / B / C по дефектам

| Дефект | A (pinned) | B (+0001) | C (0001-0006) |
|---|---|---|---|
| QF-01a | Release: **SIGSEGV** в `socket repro_qf01a` и `socket r3_stop_early` (gcc и clang), 5 из 5 повторов первичного прогона; `r3_stop_early` на gcc в дополнительной серии: 38 из 38. Один раз (матрица повторной проверки, gcc) шаг `r3_stop_early` завис до таймаута (раздел 3). Стек: `std::_Rb_tree_increment` <- `SocketServer::close` <- `SocketAcceptor::onStop` <- `Acceptor::stop`. ASan по умолчанию не видит (раздел 5.1); с `ASAN_OPTIONS=max_free_fill_size=4096:free_fill_byte=170` SEGV на том же стеке. FaultHex TSan: 42 отчёта | PASS; ASan с free-fill чисто | PASS; ASan с free-fill чисто; FaultHex TSan: 0 |
| QF-07 | `threaded repro_qf07 500 0`: утечка listener-а в 500 из 500 (Release и ASan); `r3` 199/200 (gcc), 200/200 (clang). TSan: 0 из 500, не воспроизведён | 0 | 0 |
| QF-03 | bind на `0.0.0.0`, `SocketAcceptAddress` молча игнорируется: `config_validation` 1/12 | то же | bind только `127.0.0.1`; `config_validation` 12/12; `r6.quickfix_requested_loopback_itself` PASS |
| QF-04 | сокеты остаются после неудачного `start()`, повторный `start()` невозможен; LSan: утечка `SocketServer` из `SocketAcceptor::onInitialize` (`partial_init_exception`) | то же | PASS, LSan чисто |
| QF-05 | 10 неудачных `close` с `EBADF` за 5 циклов; strace: `close(13) = -1 EBADF` | 5 | 0 |
| QF-06 | код ошибки сохраняется: сокет на пути ошибки не закрывается вовсе | то же | код сохраняется: `socket_close_keep_error`. Без него код подменяется (раздел 7) |
| QF-08 | второй acceptor на том же порту при `SocketReuseAddress=Y` отклонён с `EADDRINUSE` (INFO) | то же | то же |

`socket_createpair` на Linux использует `socketpair(AF_UNIX)` и bind не вызывает: 0006 на Linux NOT APPLICABLE.

## 5. Sanitizer diagnostics

Отнесение к ID сделано по кадру #0 обоих доступов (TSan) и по стекам, а не `classify.py`: его первичная разметка
неверна (`Mutex.h` попадает в QF-01a, `SessionState::enabled` в QF-01c, `delete` в `~SocketServer` остаётся
UNCLASSIFIED).

### 5.1 ASan / LSan

| ID | Сборки | Шаг | Тип | Место |
|---|---|---|---|---|
| QF-04 | A, B: `clang-asan-ubsan`, `clang-ubsan-collect` | `socket partial_init_exception` | LSan, утечка `SocketServer` и его карт (7 отчётов на сборку) | `FIX::SocketAcceptor::onInitialize` |
| runtime | `clang-ubsan-collect` A/B/C; FaultHex без ignorelist | шаги с отчётами UBSan | LSan, `__cxa_demangle` <- `__sanitizer::Symbolizer::PlatformDemangle` | sanitizer runtime, к QuickFIX не относится |

Других отчётов ASan нет ни в одной из 6 ASan-сборок, в том числе в A. Почему ASan не видит QF-01a: обход `std::map`
после `delete` выполняет `std::_Rb_tree_increment` из неинструментированного `libstdc++.so`, а quarantine сохраняет
содержимое освобождённого узла, поэтому обход проходит. С `max_free_fill_size=4096` освобождённая память
затирается, и A падает: `SEGV`, `#3 FIX::SocketServer::close() SocketServer.cpp:127`, `#4 SocketAcceptor::onStop()
SocketAcceptor.cpp:148`, `#5 Acceptor::stop(bool) Acceptor.cpp:230`. B и C с той же настройкой чисты.

### 5.2 UBSan vptr (QF-02)

| ID | Где видно | Место |
|---|---|---|
| QF-02a | gate (`clang-asan-ubsan`), A/B/C: первый отчёт любого шага с сессией | `Session.cpp:664`, member call on `FIX::UInt64Field` |
| QF-02b | gate и collect, A/B/C | `fix44/Message.h:70`, downcast to `FIX44::Header` |
| QF-02a, семейство | `clang-ubsan-collect`, A/B/C, 24 шага | 45 мест: `Session.cpp` 22, `Field.h` 8, `Session.h` 5, `Message.cpp` 4, `Acceptor.cpp` 3, `DataDictionary.h` 3, `DataDictionary.cpp` 2 |

- Всего 46 мест (`file:line`): 15 downcast и 31 member call, все внутри QuickFIX. Набор одинаков в A, B и C и
  совпадает с набором FaultHex без ignorelist.
- Первопричина 45 мест одна: `FieldBase` в `FieldMap` читается как типизированное поле (`getField<T>`,
  `FIELD_GET_REF`). Реестр раньше называл одно место, потому что gate останавливается на первом отчёте.
- Патчи эти места не трогают: QF-02a и QF-02b **сохраняются в C без изменений**.
- Других видов UB нет ни в одной сборке.
- Следствие для gate: в `clang-asan-ubsan` каждый шаг с сессией останавливается на первом отчёте vptr до проверок
  (в матрице `SANITIZER 0/0`). Проверки этих шагов под ASan видны в `clang-ubsan-collect`.

### 5.3 TSan

| ID | Место | Харнес A / B / C | FaultHex integration: релиз A / C; main C |
|---|---|---|---|
| QF-01a | `SocketAcceptor.cpp:116-117`, `~SocketServer` против `SocketServer::close`/`onStop` | 0 / 0 / 0 (не воспроизведён за 1 прогон) | **42 / 0; 0** |
| QF-01b | `Mutex.h:57`: чтение `m_count`/`m_threadID` до захвата в рекурсивном `Mutex::lock` (POSIX-ветка) | 125 / 112 / 120 | 49 / 48; 50 |
| QF-01c | `SessionState::lastSentTime` (`DateTime`, `FieldTypes.h:64` запись в `Session::sendRaw`) против `FieldTypes.h:503` в `withinHeartBeat` из `SocketConnection::onTimeout` | 21 / 21 / 21 | 26 / 26; 26 |
| QF-01d | `SessionState::enabled`, `receivedLogon`, `sentLogon`: `Session::logout` из `Initiator::stop` против `Session::next` | 31 / 26 / 39 | 9 / 11; 10 |
| QF-10 | только threaded: `close` в `ThreadedSocketAcceptor::onStop` против `recv` в `socketConnectionThread`; повторное использование номера fd (`fopen64` в `FileStore::open`, `listen`) | 5 / 5 / 5 (вместе с 1 `fclose`/`listen`) | 0 (FaultHex threaded не использует) |
| QF-07 | - | 0 / 0 / 0 | - |
| UNCLASSIFIED | - | 0 | 0 |

- Счётчики харнеса - повторный прогон; в первичном было QF-01b 125/117/112, QF-01c 21/21/21, QF-01d 31/31/33,
  QF-10 5/6/7. Число отчётов зависит от тайминга, набор мест - нет.
- Новых мест в C нет: все отчёты C отнесены к тем же ID и местам, что и в A; UNCLASSIFIED нет. В `ThreadedSocketAcceptor` после 0004 TSan видит
  только `Mutex::lock` (QF-01b), как в A и B.
- Классификация оставшихся:
  - QF-01b: гонка данных в upstream, формально UB. Поля проверяет только владелец мьютекса, поэтому на x86-64 вреда
    не наблюдалось. На Windows используется `CRITICAL_SECTION`, там дефект NOT APPLICABLE.
  - QF-01c: upstream. Возможно разорванное чтение `DateTime` и неверное решение о heartbeat; на x86-64 выровненная
    8-байтная запись атомарна, на практике не наблюдалось.
  - QF-01d: upstream, флаги `bool` без синхронизации при остановке. Возможное последствие: лишний или пропущенный шаг
    logout при `stop()`.
  - QF-10: вне пути FaultHex.

## 6. Ресурсы

`resource_stability 20`, внутри одного процесса до и после 20 циклов.

| Сборки | fd до/после | Потоки до/после | Listener-ы после | Сокеты циклов открыты | TIME_WAIT (INFO) |
|---|---|---|---|---|---|
| A/B/C, gcc и clang Release, socket и threaded | 4 -> 4 | 1 -> 1 | 0 | 0 | 20 |
| A/B/C TSan | 6 -> 6 | 2 -> 2 | 0 | 0 | 20 |

- TSan добавляет 2 fd и 1 поток своего runtime.
- `run_matrix.sh` после каждой сборки: fd раннера не меняются, оставшихся процессов нет.
- `r5.rebind_with_reuse_n` (`SocketReuseAddress=N`): повторный bind прошёл в 17 случаях из 18. Один раз
  (`C-gcc-release`, threaded) он получил `EADDRINUSE` при TIME_WAIT на порту. Это семантика TCP в Linux, а не утечка
  listener-а; шаг INFO.

## 7. QF-06: усиленный регрессионный тест

Проверки `r7.rejection_reports_address_in_use` и `pi.failure_reports_address_in_use` требуют в исключении именно код
отказа `bind()`: `EADDRINUSE` на Linux, `WSAEADDRINUSE` на Windows. Константы берутся символически
(`ErrorAddressInUse()`), текст ищется в формате QuickFIX (`SocketErrorTag()`: `errno[N]` / `wsaerror[N]`). Раньше
проверки (`*_reports_socket_error`) требовали только ненулевой код.

Почему этого было мало на Linux: `socket_close()` вызывает `shutdown(s, SHUT_RDWR)` до `close()`. На неподключённом
сокете `shutdown` ставит `ENOTCONN`, и исходный `EADDRINUSE` теряется, хотя код остаётся ненулевым. На Windows
механизм другой: успешный `closesocket` обнуляет код.

Мутационная проверка `scripts/qf06_mutation.sh` (gcc-release, `QFP_NETNS=1`): мутант = C, в котором
`socket_createAcceptor` на двух путях ошибки вызывает `socket_close()` вместо `socket_close_keep_error()`.

| Сборка | Вид | `r7_second_bind` | `partial_init` | Код в исключении |
|---|---|---|---|---|
| C (эталон) | socket | PASS | PASS | `errno[98]` (`EADDRINUSE`) |
| C (эталон) | threaded | PASS | PASS | `errno[98]` |
| мутант | socket | **FAIL** | **FAIL** | `errno[107]` (`ENOTCONN`) |
| мутант | threaded | **FAIL** | **FAIL** | `errno[107]` |

Итог: `QF-06 mutation: DETECTED`. Результат одинаковый в двух запусках скрипта (до и после повторного прогона
матрицы).

В матрице новые проверки выполнены 54 раза (все сборки и варианты, кроме gate, где шаги с сессией останавливаются
на vptr до проверок): 54 из 54 PASS.

До усиления тот же мутант проходил обе старые проверки (PASS с `errno[107]`). Значит, старый тест на Linux не отличал
исправленный код от неисправленного, а новый отличает.

Варианты A и B на Linux проходят новые проверки (`errno[98]`): в них сокет на пути ошибки не закрывается вовсе, и код
не теряется. Это не RED: дефект QF-06 возникает только вместе с закрытием, которое добавляет 0003.

Windows: усиленный тест на Windows **не запускался** (NOT TESTED). По `results_windows.md` исходная реализация (A) на
Windows в `r7_second_bind` уже сообщает 10048 (`WSAEADDRINUSE`), поэтому Windows RED для варианта A не ожидается и не
заявляется. Для `partial_init` код на Windows не записан; ожидается тот же 10048 (блокирующий сокет с
`SO_EXCLUSIVEADDRUSE`, второй сокет без `SO_REUSEADDR`), но это ожидание, не факт.

## 8. Совместимость с FaultHex

| Ревизия | Вариант | gcc | clang | clang-asan-ubsan (ignorelist) | без ignorelist | TSan integration |
|---|---|---|---|---|---|---|
| релиз `fc3e5eee3092` | A | 144/144 | 144/144 | 144/144 | 122/144 | 126 отчётов (QF-01a 42, 01b 49, 01c 26, 01d 9) |
| релиз `fc3e5eee3092` | C | 144/144 | 144/144 | 144/144 | 122/144 | 85 отчётов (QF-01a 0, 01b 48, 01c 26, 01d 11) |
| main `d83906aa60b5` (M0.8) | C | 171/171 | 171/171 | 171/171 | 149/171 | 86 отчётов (QF-01a 0, 01b 50, 01c 26, 01d 10) |

- Без ignorelist падают ровно 22 теста на обеих ревизиях и в обоих вариантах; причина одна: vptr QF-02 внутри
  QuickFIX (46 мест), в коде FaultHex ни одного. **Vptr ignorelist для QuickFIX остаётся нужен.**
- Все 18 тестов `cli.*`, демо `baseline`, `recovery`, `duplicate.healthy`, `duplicate.buggy` (с явной проверкой
  exit 1) и тесты journal/evidence проходят с C на обеих ревизиях.
- `cli.version_reports_pins` проходит и с C: по `--version` патченая сборка от upstream не отличается.
- Между `fc3e5ee` и `d83906a` не менялись `engine.cpp`, `session_config.cpp`, `cmake/`, `tests/data/` и presets.
- FaultHex использует только `SocketAcceptor` и `SocketInitiator`, `start()`/`stop()`, `FileStore`,
  `PersistMessages=Y`; `SocketAcceptAddress`, `AllowedRemoteAddresses`, `SocketReuseAddress` не задаёт. Функции, у
  которых 0002 меняет сигнатуры, FaultHex не вызывает.

## 9. Различия Windows и Linux

| # | Что | Windows | Linux | Объяснение |
|---|---|---|---|---|
| 1 | QF-01a в A, Release | PASS 3/3, дефект не виден | **CRASH** (SIGSEGV) в `repro_qf01a`, `r3_stop_early` | glibc malloc сразу переиспользует освобождённый узел `std::map`, обход читает чужие данные. На Windows в Release сбоя не было; причина в аллокаторе там не проверялась |
| 2 | QF-01a в A под ASan | `heap-use-after-free` | не обнаружен штатно; SEGV с `max_free_fill_size` | обход идёт в неинструментированном `libstdc++.so`, quarantine сохраняет содержимое |
| 3 | `threaded repro_qf07 20 300` | выполняется | N/A | хук задержки старта потока есть только на Windows |
| 4 | `threaded config_validation` в A | 1/12 | 0/12 | дополнительно срабатывает утечка QF-07 в проверке `no_listeners_after_shutdown` |
| 5 | `r6_loopback` | 6 проверок | 4 проверки + N/A | в network namespace нет внешнего адреса хоста |
| 6 | QF-05 | 10 / 5 / 0 `WSAENOTSOCK` | 10 / 5 / 0 `EBADF` | совпадает |
| 7 | QF-07 под TSan | TSan нет | 0 из 500 | TSan сериализует потоки и меняет тайминг; в Release и ASan 500/500 |
| 8 | Механизм QF-06 | успешный `closesocket` обнуляет код | `shutdown()` подменяет код на `ENOTCONN` | итог одинаковый: без `socket_close_keep_error` код неверный |
| 9 | QF-08 | второй acceptor на том же порту принят | отклонён `EADDRINUSE` | `SO_REUSEADDR` в Linux не разрешает второй LISTEN-сокет |
| 10 | Ресурсы A против C | у C на 44 handle меньше | fd 4 -> 4 во всех вариантах | гипотеза: в A/B `socket_createpair` на Windows резолвит `localhost` и загружает DNS-резолвер, 0006 использует литерал. На Linux `socketpair` без резолвера. На Windows не проверялось |
| 11 | `r5` reuse N | отказов нет | 1 `EADDRINUSE` из 18 | TIME_WAIT на стороне acceptor-а в Linux |
| 12 | UBSan, TSan | NOT APPLICABLE | выполнены | у MSVC нет этих санитайзеров |

Ни одно расхождение не меняет вывода о том, нужен ли патч.

## 10. Выводы по патчам

| Патч | Нужен FaultHex | Linux | Публичный API | ABI | Штатный режим | Сопровождение |
|---|---|---|---|---|---|---|
| 0001 | **да**: FaultHex вызывает `stop()` в каждом прогоне; без патча SIGSEGV и 42 TSan-отчёта | устраняет QF-01a (краш 5/5 -> 0) и QF-07 (500/500 -> 0) | без изменений | без изменений | `onStop()` после `thread_join`; `stop()` у `SocketAcceptor` дольше на время выхода потока (максимум r1: около 2,0 -> 3,0 с) | низкое: одна строка, upstream PR #740 |
| 0002 | **да, вместе с настройкой**: без `SocketAcceptAddress` патч ничего не меняет, и FaultHex слушает `0.0.0.0` | с настройкой bind только `127.0.0.1`, `config_validation` 12/12 | новая настройка `SocketAcceptAddress`; новые `Acceptor::validateAcceptAddresses`, `socket_isIPv4Address` | **меняется**: удалены `socket_createAcceptor(int,bool)` и `SocketServer::add(int,bool,bool,int,int)`, добавлены новые сигнатуры; раскладка классов не меняется. FaultHex линкует статически и эти функции не вызывает | без настройки как upstream | **высокое**: 11 файлов, SSL-варианты проверены только сборкой (`gcc-ssl-compile` OK), upstream-аналога нет |
| 0003 | **да**: `start_broker` FaultHex повторяет попытку при ошибке bind | нужен и на Linux: без сохранения кода `EADDRINUSE` подменяется на `ENOTCONN` (раздел 7); часть `SO_EXCLUSIVEADDRUSE` только Windows | без изменений | без изменений | на успешном пути без изменений | низкое |
| 0004 | **частично**: нужна часть `SocketAcceptor` (без неё LSan-утечка `SocketServer`); часть `ThreadedSocketAcceptor` вне пути FaultHex | `partial_init*` в C PASS; TSan без новых гонок | новые закрытые методы `SocketAcceptor::releaseServer`, `ThreadedSocketAcceptor::closeListeners` | добавлены символы, раскладка не меняется | на успешном `start()` без изменений | среднее: самый большой патч, зависит от 0001 |
| 0005 | **да на Linux**: каждый `stop()` иначе дважды закрывает listener, второй `close` может закрыть чужой fd | `EBADF` 10 / 5 / 0 | без изменений | без изменений | без второго `close` | низкое |
| 0006 | только для Windows-версии | NOT APPLICABLE: на Linux `socketpair(AF_UNIX)` | без изменений | без изменений | на Windows пара на `127.0.0.1` | низкое |

Итог: стек принят с условиями. 0001, 0003 и 0005 нужны FaultHex на Linux уже сейчас; 0002 и 0004 нужны, но дороже в
сопровождении; у 0002 разрыв ABI двух символов, для статической линковки FaultHex безопасен. 0006 нужен только на
Windows.

## 11. Условия интеграции в FaultHex

### 11.1 Блокируют интеграцию в M0.9

Дефектов QuickFIX, блокирующих M0.9, нет. Условия на стороне FaultHex и комплекта:

1. Исправления комплекта из раздела 2 (внесены в эту ветку).
2. Усиленный тест QF-06 (внесён в эту ветку, раздел 7).
3. `SocketAcceptAddress=127.0.0.1` в конфигурации FaultHex на всех платформах; на Windows также
   `SocketReuseAddress=N` (QF-03, QF-08).
4. Стек патчей виден в `--version` (сейчас `cli.version_reports_pins` не различает сборки).
5. Vptr ignorelist для `quickfix-src` сохраняется, плюс информационный job без ignorelist; gate vptr держится на
   `halt_on_error=1`.

### 11.2 Блокируют только внешний пилот

1. QF-02a/b (46 мест vptr в upstream): исправить или формально принять ограничение.
2. QF-01b/c/d (TSan, upstream): исправить или формально принять с оценкой последствий для `stop()` и heartbeat.
3. QF-11 (`~SocketMonitor` не закрывает сокеты незавершённого connect у `SocketInitiator`, который FaultHex
   использует): `resource_stability` прироста fd не показал, но не создаёт незавершённых connect. Целевым сценарием
   **не проверен**.

### 11.3 Допустимые документированные ограничения

1. Разрыв ABI 0002 (два символа).
2. `stop()` у `SocketAcceptor` до 1 с дольше (0001).
3. Vptr ignorelist для QuickFIX.
4. TIME_WAIT при `SocketReuseAddress=N` (1 из 18); `start_broker` повторяет попытку.
5. QF-12 (разрушение без `stop()`): FaultHex всегда вызывает `stop()`; правило использования.
6. 0001 не покрывает `stop()` из другого потока при `block()`/`poll()`; FaultHex их не использует.

### 11.4 Вне пути FaultHex

QF-10 и fd-гонки `ThreadedSocketAcceptor`; threaded-часть 0004; QF-09 (`AllowedRemoteAddresses` проверяется после
`Session::next()` для Logon, подтверждено чтением `SocketConnection.cpp:173-183`; FaultHex настройку не использует);
SSL-acceptor-ы; 0006 на Linux.

## 12. Известные ограничения проверки

- Каждая сборка прогнана один раз; число повторов указано там, где делались дополнительные.
- `classify.py` размечает TSan и ASan неверно; выводы сделаны по стекам. Сам скрипт в этой ветке не исправлялся.
- Перехват `--wrap` не действует внутри разделяемых библиотек; задержки старта потока на Linux нет (`N/A`).
- `double_close` видит только `EBADF`; закрытие чужого, уже переиспользованного fd он не обнаружит.
- QF-11 целевым сценарием не проверялся.
- Причина однократного зависания A-gcc `r3_stop_early` не установлена: оно не повторилось за 38 запусков (раздел 3).
- QF-01a и QF-07 под TSan харнеса не воспроизведены за 1 прогон; QF-01a виден в TSan FaultHex.
- SSL-код QuickFIX проверен только компиляцией (12 предупреждений deprecated OpenSSL 3 API в upstream-коде).
- Усиленный QF-06 на Windows не запускался.
- FaultHex в повторной проверке не перезапускался (раздел 1).

## 13. Вердикты

```
PATCH STACK:               ACCEPTED WITH CONDITIONS
LINUX VERIFICATION:        PASSED
WINDOWS/LINUX PARITY:      CONFIRMED (12 расхождений, все объяснены)
FAULTHEX M0.9 INTEGRATION: CONDITIONAL GO (условия 11.1)
EXTERNAL PILOT:            NO-GO (условия 11.2)
```

Windows-портирование FaultHex можно начинать с текущим стеком из 6 патчей. Отдельный этап исправлений QuickFIX до
портирования не нужен; он нужен до внешнего пилота.
