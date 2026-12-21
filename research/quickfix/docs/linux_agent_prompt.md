# Задание: независимая Linux-проверка QuickFIX patch stack (QF-Preflight Linux)

Этот текст целиком передаётся агенту, который работает на Linux-машине. Других материалов агенту не нужно.

---

Ты проверяешь на Linux исследовательский patch stack для QuickFIX, который использует проект FaultHex. Код, патчи,
тесты и скрипты лежат в публичном репозитории FaultHex, в ветке `research/quickfix-cross-platform`, каталог
`research/quickfix/`. До тебя Linux-проверка не выполнялась ни разу: есть только Windows-результаты и синтаксическая
кросс-компиляция. Твоя задача - получить настоящие Linux-результаты и честно их описать.

## Ограничения

- Только локальная работа. Не делать push, не создавать issues, pull requests, теги, релизы; не писать в upstream
  QuickFIX или FaultHex.
- Не менять ветку `main` и ветку `research/quickfix-cross-platform`. Все правки скриптов - только в локальной копии,
  каждую описать в отчёте (что, почему, diff).
- Не ослаблять compiler и sanitizer gates. Не добавлять suppression-файлы, `-fno-sanitize=...`, ignorelist-ы,
  `halt_on_error=0` в gate-конфигурации и т. п. Если без этого что-то не проходит - это результат, его надо
  записать.
- Не подключаться к внешним FIX-контрагентам и торговым системам. Все сценарии работают только на loopback.
- Не публиковать результаты; вернуть их пользователю.

## Правила статусов

- Статусы: `PASS`, `FAIL`, `BLOCKED`, `NOT TESTED`, `NOT APPLICABLE` (с причиной).
- Не выдавать непроведённую проверку за пройденную. Не выдумывать числа: каждое число - из лога или файла
  результатов.
- Отсутствие воспроизведения дефекта на исходной версии (вариант A) не доказывает, что дефекта нет. Пишется
  "не воспроизведён за N итераций в конфигурации X".
- Ненулевой код возврата на вариантах A и B ожидаем: так воспроизводятся дефекты. Оценивается сравнение A/B/C.
- Отделять от дефектов QuickFIX:
  - TIME_WAIT;
  - ресурсы sanitizer runtime;
  - ресурсы тестовой инфраструктуры.
- `scripts/classify.py` даёт только первичную разметку. Каждое отнесение отчёта санитайзера к ID дефекта
  подтверждать по стеку.

## Среда

Нужны: x86_64 Linux (целевая - Arch; допустимо Ubuntu 24.04 как CI FaultHex), GCC 14 или новее, Clang 19 или новее с
compiler-rt (ASan, UBSan, TSan), CMake 3.25 или новее, Ninja, git, Python 3, curl, `timeout`, `unshare`, `setarch`,
`pgrep`, `ss`, OpenSSL dev headers (для `--with-ssl`). Доступ в интернет нужен для `codeload.github.com` и
`github.com`.

Arch:

```sh
sudo pacman -S --needed base-devel gcc clang compiler-rt llvm cmake ninja git python curl util-linux iproute2 procps-ng openssl
```

Ubuntu 24.04:

```sh
sudo apt-get install -y gcc-14 g++-14 clang-19 libclang-rt-19-dev cmake ninja-build git python3 curl util-linux iproute2 procps libssl-dev
```

Если `gcc`, `g++`, `clang`, `clang++` в `PATH` указывают на другие версии, скрипты возьмут их; тогда сделать
симлинки в отдельном каталоге в начале `PATH` и отметить это в отчёте. Устанавливать пакеты только с разрешения
владельца машины.

Если TSan падает при старте с `FATAL: ThreadSanitizer: unexpected memory mapping`, перезапустить шаги с
`QFP_NO_ASLR=1` и записать это. Если доступно `unshare -rn`, запускать с `QFP_NETNS=1`: тесты окажутся в
отдельном сетевом пространстве только с loopback.

## Получение кода

```sh
git clone https://github.com/MarvinParanoid/FaultHex.git faulthex
cd faulthex
git fetch origin research/quickfix-cross-platform
git worktree add ../faulthex-qf-research FETCH_HEAD
cd ../faulthex-qf-research
git rev-parse HEAD            # записать в отчёт; сверить с SHA, который сообщил пользователь
cd research/quickfix
chmod +x scripts/*.sh scripts/*.py
```

Сначала прочитать `README.md`, `MANIFEST.txt`, `docs/defect_registry.md`, `docs/patch_review.md`,
`docs/results_windows.md`.

## Выполнение

Полный прогон, занимает от одного до нескольких часов:

```sh
mkdir -p work && scripts/run_all.sh --with-ssl 2>&1 | tee work/run_all.log
```

Он выполняет по порядку:

1. `collect_env.sh`: версии инструментов, ядро, лимиты.
2. `scan_package.sh`: проверка комплекта на секреты и локальные пути.
3. `verify_pin.sh --git`: сумма архива и сравнение архива с git-коммитом. На Linux ожидается полное совпадение,
   включая symlink-и `src/python3`. Различия записать.
4. `prepare_sources.sh A|B|C`: распаковка, патчи, сверка суммы дерева с манифестом.
5. `build_matrix.sh`: 3 варианта × `gcc-release`, `clang-release`, `clang-asan-ubsan`, `clang-ubsan-collect`,
   `clang-tsan`; затем `gcc-ssl-compile` для C.
6. `run_matrix.sh`: 35 шагов `tests/plan.txt` в каждой сборке.
7. `classify.py`: первичная разметка отчётов санитайзеров.
8. `faulthex_compat.sh`: FaultHex на релизном коммите из манифеста (A и C) и на `origin/main` (C). Presets
   `gcc`, `clang`, `clang-asan-ubsan`, плюс `clang-asan-ubsan-noignore` и `clang-tsan`.

Шаги можно запускать по отдельности, команды есть в `README.md`, раздел 5. Если шаг упал из-за самого скрипта, а не
из-за проверяемого кода, исправить локально, описать правку и перезапустить только этот шаг.

## Что ответить по существу

1. **Pin и патчи.** Совпала ли сумма архива; применились ли все шесть патчей; совпали ли суммы деревьев A/B/C с
   `MANIFEST.txt`. Если суммы не совпали - разобрать, в каких файлах различие.
2. **Original vs patched.** Для каждого шага плана - статус в A, B, C по каждой сборке. Отдельно:
   - QF-01a: `heap-use-after-free` в A под ASan; есть ли он в B и C;
   - QF-07: число утечек listener-а в `repro_qf07` и `r3_stop_early` по вариантам;
   - QF-03: адреса bind в A и C; `config_validation`;
   - QF-04, QF-05, QF-06: `partial_init*`, `r7_second_bind`, `double_close`.
3. **QF-02 (UBSan vptr).** Это основной вопрос, на Windows он не проверялся. Какие vptr-отчёты дают
   `clang-asan-ubsan` и `clang-ubsan-collect` для A и C:
   - QF-02a: `Session.cpp`, `getField<T>`, reinterpret_cast;
   - QF-02b: `fix44/Message.h`, getHeader;
   - есть ли отчёты, которых нет в реестре.

   Патчи QF-02 не трогают. Если в C отчётов нет, выяснить почему: путь не пройден или отчёт не возник. «Чисто» без
   объяснения не принимается.
4. **TSan.** Отчёты по вариантам, сопоставленные с QF-01a, QF-01b, QF-01c, QF-01d, QF-07. Новые гонки - отдельным
   списком со стеком.
5. **Ресурсы.** `resource_stability 20` и `r5_rebind`:
   - fd, потоки, listener-ы, сокеты до и после;
   - TIME_WAIT отдельно;
   - что из этого принадлежит sanitizer runtime и инфраструктуре тестов.
6. **FaultHex.** Для релизного коммита и для `origin/main`:
   - ctest и оба бинарника по каждому preset, для A и C;
   - `cli.demo.baseline`, `cli.demo.recovery`, `cli.demo.duplicate.healthy`, `cli.demo.duplicate.buggy`
     (ожидаемый exit 1);
   - exit-code тесты `cli.*`;
   - journal и evidence.
7. **Нужен ли ещё vptr ignorelist** FaultHex (`src:*quickfix-src/*`) с вариантом C. Ответ по
   `C-clang-asan-ubsan-noignore`, со списком отчётов, которые остаются без него. Ignorelist в FaultHex не менять.
8. **SSL.** Компилируется ли вариант C с `HAVE_SSL=ON` (`gcc-ssl-compile`).

## Что вернуть

1. Заполненный `report/REPORT_TEMPLATE.md` (на русском, без длинных тире).
2. Архив `work/qfp-results-<время>.tar.gz` и `work/run_all.log`. Перед отдачей проверить их на имена хостов,
   пользователей, домашние каталоги и внутренние адреса, при необходимости заменить на `<host>`, `<user>`,
   `<home>`.
3. SHA проверенного коммита ветки и коммитов FaultHex (`status.txt`).
4. Список локальных правок скриптов с diff, если они были.
5. Вердикты в формате:

```
PATCH STACK:          ACCEPTED / ACCEPTED WITH CONDITIONS / REJECTED
LINUX VERIFICATION:   PASSED / PARTIAL / FAILED / NOT EXECUTED
FAULTHEX INTEGRATION: GO / CONDITIONAL GO / NO-GO
EXTERNAL PILOT:       GO / CONDITIONAL GO / NO-GO
```

с обоснованием каждого. `LINUX VERIFICATION: PASSED` возможен только если все сборки собраны и все шаги варианта C
прошли без FAIL, TIMEOUT, CRASH и без необъяснённых отчётов санитайзеров. Известные открытые дефекты (QF-02,
QF-01b/c/d) не делают проверку FAILED, но должны быть подтверждены или опровергнуты конкретными отчётами.

После этого остановиться и ждать ревью.
