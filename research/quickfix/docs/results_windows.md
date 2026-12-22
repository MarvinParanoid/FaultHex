# Результаты Windows-прогонов

Дата: 2026-12-21. Деревья QuickFIX подготовлены `scripts/prepare_sources.sh` (суммы совпали с `MANIFEST.txt`).
Харнес собран из `tests/` и прогнан по `tests/plan.txt`, 35 шагов на сборку.

## Среда

| | |
|---|---|
| ОС | Windows Server 2025, build 26100, x64 |
| Компилятор | MSVC 19.44.35222 (VS 2022, toolset 14.44.35207) |
| CMake / генератор | 4.2.1 / Ninja |
| Флаги | Release: `/O2 /Ob2 /DNDEBUG -std:c++latest -MT -Z7 /permissive- /utf-8`; харнес `/W4 /WX`, QuickFIX подключён как SYSTEM (`/external:W0`) |
| ASan | `/fsanitize=address` на всех целях, включая QuickFIX; линковка `/INFERASANLIBS`; `ASAN_OPTIONS` по умолчанию |
| UBSan, TSan | NOT APPLICABLE: нет в MSVC; `clang-cl -fsanitize=vptr` для `x86_64-pc-windows-msvc` не поддерживается |
| Сеть | только loopback: перехват `bind` переписывает `INADDR_ANY` на 127.0.0.1, bind на внешние адреса отклоняется |

Сборки: `A-rel`, `B-rel`, `C-rel` (без санитайзеров), `A-asan`, `B-asan`, `C-asan`. Все шесть собрались без ошибок и
предупреждений.

## Матрица

Ячейка: итог шага, число пройденных проверок из всех, `N/A` с числом неприменимых проверок, тип отчёта ASan.
`exit 1` с отчётом ASan: процесс остановлен санитайзером, оставшиеся проверки шага не выполнялись.

| Шаг | A-rel | B-rel | C-rel | A-asan | B-asan | C-asan |
|---|---|---|---|---|---|---|
| `socket_repro_qf01a_3000` | PASS 3/3 | PASS 3/3 | PASS 3/3 | exit 1 1/1 **heap-use-after-free** | PASS 3/3 | PASS 3/3 |
| `threaded_repro_qf07_500_0` | FAIL 0/1 | PASS 1/1 | PASS 1/1 | FAIL 0/1 | PASS 1/1 | PASS 1/1 |
| `threaded_repro_qf07_20_300` | FAIL 0/1 | PASS 1/1 | PASS 1/1 | FAIL 0/1 | PASS 1/1 | PASS 1/1 |
| `socket_repro_qf03` | FAIL 2/3 | FAIL 2/3 | PASS 3/3 | FAIL 2/3 | FAIL 2/3 | PASS 3/3 |
| `threaded_repro_qf03` | FAIL 2/3 | FAIL 2/3 | PASS 3/3 | FAIL 2/3 | FAIL 2/3 | PASS 3/3 |
| `socket_config_validation` | FAIL 1/12 | FAIL 1/12 | PASS 12/12 | FAIL 1/12 | FAIL 1/12 | PASS 12/12 |
| `threaded_config_validation` | FAIL 1/12 | FAIL 1/12 | PASS 12/12 | FAIL 1/12 | FAIL 1/12 | PASS 12/12 |
| `socket_r1_repeat_20` | PASS 2/2 | PASS 2/2 | PASS 2/2 | PASS 2/2 | PASS 2/2 | PASS 2/2 |
| `threaded_r1_repeat_20` | FAIL 1/2 | PASS 2/2 | PASS 2/2 | FAIL 1/2 | PASS 2/2 | PASS 2/2 |
| `socket_r2_stop_active_0` | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 |
| `threaded_r2_stop_active_0` | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 |
| `socket_r2_stop_active_1` | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 |
| `threaded_r2_stop_active_1` | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 | PASS 5/5 |
| `socket_r3_stop_early_200` | PASS 4/4 | PASS 4/4 | PASS 4/4 | exit 1 2/2 **heap-use-after-free** | PASS 4/4 | PASS 4/4 |
| `threaded_r3_stop_early_200` | FAIL 0/3 N/A 1 | PASS 3/3 N/A 1 | PASS 3/3 N/A 1 | FAIL 0/3 N/A 1 | PASS 3/3 N/A 1 | PASS 3/3 N/A 1 |
| `socket_r5_rebind` | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 |
| `threaded_r5_rebind` | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 |
| `socket_r6_loopback` | FAIL 5/6 | FAIL 5/6 | PASS 6/6 | FAIL 5/6 | FAIL 5/6 | PASS 6/6 |
| `threaded_r6_loopback` | FAIL 5/6 | FAIL 5/6 | PASS 6/6 | FAIL 5/6 | FAIL 5/6 | PASS 6/6 |
| `socket_r7_second_bind` | FAIL 6/7 | FAIL 6/7 | PASS 7/7 | FAIL 6/7 | FAIL 6/7 | PASS 7/7 |
| `threaded_r7_second_bind` | FAIL 6/7 | FAIL 6/7 | PASS 7/7 | FAIL 6/7 | FAIL 6/7 | PASS 7/7 |
| `socket_r8_resend` | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 |
| `threaded_r8_resend` | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 |
| `socket_r9_filestore` | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 |
| `threaded_r9_filestore` | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 | PASS 9/9 |
| `socket_partial_init` | FAIL 6/7 | FAIL 6/7 | PASS 7/7 | FAIL 6/7 | FAIL 6/7 | PASS 7/7 |
| `threaded_partial_init` | FAIL 2/6 | FAIL 2/6 | PASS 7/7 | FAIL 2/6 | FAIL 2/6 | PASS 7/7 |
| `socket_partial_init_exception` | FAIL 1/6 | FAIL 1/6 | PASS 6/6 | FAIL 1/6 | FAIL 1/6 | PASS 6/6 |
| `threaded_partial_init_exception` | FAIL 1/6 | FAIL 1/6 | PASS 6/6 | FAIL 1/6 | FAIL 1/6 | PASS 6/6 |
| `socket_client_disconnect` | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 |
| `threaded_client_disconnect` | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 | PASS 10/10 |
| `socket_resource_stability_20` | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 |
| `threaded_resource_stability_20` | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 | PASS 6/6 |
| `socket_vptr_probe` | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 | PASS 4/4 |
| `socket_double_close_5` | FAIL 1/2 | FAIL 1/2 | PASS 2/2 | FAIL 1/2 | FAIL 1/2 | PASS 2/2 |

## Итог по вариантам

| Сборка | PASS | FAIL | Отчёты ASan |
|---|---|---|---|
| A-rel | 18 | 17 | - |
| B-rel | 22 | 13 | - |
| C-rel | 35 | 0 | - |
| A-asan | 16 | 17 (+2 остановлены ASan) | 2 × heap-use-after-free (QF-01a) |
| B-asan | 22 | 13 | нет |
| C-asan | 35 | 0 | нет |

## Разбор по дефектам

**QF-01a (use-after-free `m_pServer`).** В Release не виден: `socket_repro_qf01a` проходит во всех вариантах.
Под ASan в A:

- `repro_qf01a 3000` и `r3_stop_early 200` останавливаются с `heap-use-after-free`;
- чтение: `SocketServer::close` ← `SocketAcceptor::onStop` ← `Acceptor::stop` (основной поток);
- освобождение: `SocketServer::~SocketServer` ← `SocketAcceptor::onStart` ← `Acceptor::startThread` (поток
  acceptor-а).

В B и C (0001) отчётов нет. Это значит «не воспроизведено за 3000 и 200 итераций под MSVC ASan», а не доказательство
отсутствия гонки; TSan на Linux не выполнялся.

**QF-07 (утечка listener-а `ThreadedSocketAcceptor`).**

| | A-rel | A-asan | B, C |
|---|---|---|---|
| `repro_qf07 500 0` | 500 из 500 | 499 из 500 | 0 |
| `repro_qf07 20 300` (задержка старта потока 300 мс) | 20 из 20 | 20 из 20 | 0 |
| `r3.stop_right_after_start` | 199 из 200 | 200 из 200 | 0 |
| `r3.stop_before_acceptor_thread_runs` | 20 из 20 | 20 из 20 | 0 |

В A падает и `threaded r1.same_object_restart`: повторный `start()` того же объекта получает `WSAEADDRINUSE`
(10048), потому что listener прошлого запуска остался открыт.

**QF-03 (bind на `INADDR_ANY`).** В A и B QuickFIX запрашивает `0.0.0.0` для каждого listener-а, а сигнальная пара
`SocketMonitor` - `0.0.0.0:0`. `SocketAcceptAddress` молча игнорируется: в `config_validation` все 11 значений
приняты (в том числе `''`, `0`, `127.1`, `0177.0.0.1`, `localhost`, `256.0.0.1`, `::1`). В C:

- запросов `0.0.0.0` нет;
- недопустимые значения и конфликт адресов на одном порту дают `ConfigError` до создания сокетов;
- `r6_loopback`: listener отвечает только на 127.0.0.1.

**QF-04 (частичная инициализация).** В A и B после неудачного `start()` остаются открытые сокеты и listener-ы.
Повторный `start()` падает с `WSAEADDRINUSE` (10048). В C:

- `partial_init`, `partial_init_exception` и `r7_second_bind` проходят;
- повторный `start()` после устранения причины работает;
- при неверном `SocketSendBufferSize=abc` - `ConfigError: Illegal value abc for SocketSendBufferSize`, сокетов не
  остаётся.

**QF-05 (двойной close).**

| Вариант | Неудачных `closesocket` с `WSAENOTSOCK` за 5 циклов |
|---|---|
| A | 10 |
| B | 5 |
| C | 0 |

**QF-06 (код ошибки).** Этот план QF-06 не различает. `r7.rejection_reports_socket_error` проходит во всех вариантах,
код 10048 есть и в A. В A сокет после ошибки не закрывается, поэтому код и не теряется. Потеря возникает только
вместе с закрытием, которое добавляет 0003. Значит, тест показывает только одно: 0003 код не теряет.

Примечание 2026-12-22: проверка переименована в `r7.rejection_reports_address_in_use` (и
`pi.failure_reports_address_in_use`) и теперь требует именно `WSAEADDRINUSE` / `EADDRINUSE`. Результат выше получен
старой проверкой; код 10048 в A означает, что A прошёл бы и новую. Усиленная проверка на Windows не запускалась,
см. `linux_verification.md`, раздел 7.

**QF-08 (`SocketReuseAddress=Y` по умолчанию).** INFO во всех вариантах: второй acceptor на том же порту принят
системой. Патчи поведение по умолчанию не меняют. В C при `SocketReuseAddress=N` ставится `SO_EXCLUSIVEADDRUSE`
(`r5_rebind`: повторный bind после stop успешен, TIME_WAIT на порту 1).

**QF-02 (vptr).** `vptr_probe` проходит оба пути (`Session::persist`, `FIX44::Message::getHeader`). На Windows
проверить нельзя, см. «Среда».

## Ресурсы (`resource_stability 20`)

Handles и потоки до и после 20 циклов logon/ордер/stop, в одном процессе:

| Сборка | socket: handles | threaded: handles | Потоки | Listener-ы | TIME_WAIT |
|---|---|---|---|---|---|
| A-rel | 113 → 113 | 113 → 113 | ≤ исходного | 0 | 20 / 20 |
| B-rel | 112 → 112 | 113 → 113 | ≤ исходного | 0 | 21 / 21 |
| C-rel | 69 → 69 | 70 → 70 | ≤ исходного | 0 | 20 / 21 |
| A-asan | 139 → 139 | 139 → 139 | ≤ исходного | 0 | 20 / 20 |
| B-asan | 138 → 138 | 139 → 139 | ≤ исходного | 0 | 20 / 20 |
| C-asan | 95 → 95 | 96 → 96 | ≤ исходного | 0 | 20 / 20 |

- Утечек handle-ов, потоков и listener-ов в нормальном цикле нет ни в одном варианте.
- Абсолютный уровень handle-ов у C ниже, чем у A и B, на 44. Причина не выяснена. Между процессами числа не
  сравниваются.
- TIME_WAIT принадлежит ядру, а не процессу, и выведен отдельно (INFO). Его число не входит в критерий PASS.

## Что не проверялось на Windows

- UBSan, vptr, TSan: инструментов нет.
- `clang-cl`-сборки.
- SSL-сборка QuickFIX.
- FaultHex: проект собирается только на Linux.
