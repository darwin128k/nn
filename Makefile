# Сборка и конвейер проекта nn — выученные нормы по данным NHANES.
#
#   make fetch    — скачать публичные данные NHANES (нужна сеть, PowerShell)
#   make prepare  — свести XPT в таблицу out/table.csv
#   make train    — обучить нормы, получить out/norms_weights.c и отчёты
#   make check    — собрать и запустить проверку границ из сгенерированных весов
#   make emit     — выгрузить кривую нормы в дерево eva (данные) и в CSV
#   make verify   — сверить, что eva читает из таблицы то же, что выучено здесь
#   make all      — prepare + train + check (без скачивания)
#
# Компилятор: gcc (mingw-w64 или Linux). Сторонних библиотек нет.

# GNU make приносит своё значение CC=cc, и `?=` его не перекрывает: сборка ушла
# бы на `cc`, которого на другой машине может не быть. Значение из окружения и
# из командной строки (`make CC=clang`) эта проверка не трогает.
ifeq ($(origin CC),default)
CC := gcc
endif
CC      ?= gcc
CFLAGS  ?= -O2 -std=c99 -Wall -Wextra
SRC     := src
OUT     := out
DATA    := data/nhanes
VDB     := data/vitaldb
SEPSIS  := data/sepsis
MIMIC   ?= data/mimic_iv
SEPSIS_DIR ?= $(SEPSIS)/training_setA
EVA_DIR   ?= ../eva
EVA_BUILD ?= $(EVA_DIR)/build
EVA_CURVE ?= $(EVA_DIR)/src/eva/body/norm/learned/curve.c
EVA_DAY   ?= $(EVA_DIR)/src/eva/body/day/learned/weights.c
EVA_VITALS ?= $(EVA_DIR)/src/eva/body/day/learned/vitals/weights.c
ORGANS    := data/organ_mass
EVA_ORGAN_MASS ?= $(EVA_DIR)/src/eva/body/organ/mass_data.c
EVA_OUTCOME    ?= $(EVA_DIR)/src/eva/body/outcome/data.c
EVA_TREATMENT  ?= $(EVA_DIR)/src/eva/body/treatment/data.c
EVA_DYNAMICS   ?= $(EVA_DIR)/src/eva/body/dynamics/data.c
EVA_DYNAMICS_MAP ?= $(EVA_DIR)/src/eva/body/dynamics/map/data.c
EVA_DISEASE    ?= $(EVA_DIR)/src/eva/body/disease/data.c

# С 05.12.2026 nn читает XPORT, CSV и JSON через кирпичи lh (lh/core/xpt,
# lh/core/csv и lh/core/web/json), поэтому правилам ниже нужны заголовки и архив
# библиотеки. lh лежит в lib/lh — подмодуль (github.com/darwin128k/lh),
# зависимость nn, как у eva; собранный архив библиотеки должен быть в
# $(LH_DIR)/build, собирает его цель lh.
LH_DIR ?= lib/lh
LH_INC ?= -I $(LH_DIR)/include -I $(LH_DIR)/build/include
LH_LIB ?= $(LH_DIR)/build/liblh.a
LH_CMAKE ?= cmake
LH_CMAKE_GEN ?= Ninja
LH_BUILD_TYPE ?= Release

# lh — подмодуль lib/lh. Архива liblh.a в репозитории lh нет: после
# git submodule update --init его нужно собрать. Тесты, примеры и документацию
# не собираем — nn нужна только библиотека.
#
# Тип сборки — Release: на Debug-архиве (-O0) разбор книги A_P_53.xlsx занимал
# 9,9 с CPU (дерево XML 5,1 с, обход с печатью 3,9 с), на Release — 1,8 с
# (дерево 0,5 с, обход с печатью 1,2 с). Вывод инструментов при этом байт-в-байт
# тот же: стенды zip 46/46, xlsx 130/130, XPORT 182/184 (два отличия — пути в
# сообщениях). Переопределяется: make lh LH_BUILD_TYPE=Debug.
lh:
	$(LH_CMAKE) -S $(LH_DIR) -B $(LH_DIR)/build -G $(LH_CMAKE_GEN) -DCMAKE_BUILD_TYPE=$(LH_BUILD_TYPE) -DLH_BUILD_TESTS=OFF -DLH_BUILD_EXAMPLES=OFF -DLH_BUILD_DOCS=OFF -DLH_BUILD_BENCH=OFF
	$(LH_CMAKE) --build $(LH_DIR)/build --target lh

BINARIES := $(OUT)/prepare.exe $(OUT)/train_norms.exe $(OUT)/norms_check.exe dump.exe

.PHONY: all fetch prepare train check emit verify emit_people verify_people \
        fetch_vitaldb fetch_sepsis days sepsis_days train_day train_vitals verify_day drift ranges clean \
        emit_published false_alarm hapin_children emit_day check_eva_child emit_child emit_curve \
        emit_dysfunction verify_sepsis fetch_mimic mimic_states verify_treatment \
        emit_organ_mass verify_organ_mass sofa6 \
        fetch_cinc cinc_states cinc_sofa fetch_eicu eicu_states eicu_sofa outcome_risk \
        emit_outcome check_eva_outcome eicu_hazard \
        eicu_treatment emit_treatment \
        probe_dynamics emit_dynamics check_eva_dynamics \
        sleep_edf_check \
        fetch_world world_panels world_panel emit_world \
        measure_disease emit_disease \
        concern_outcomes lh

all: check

fetch:
	powershell -ExecutionPolicy Bypass -File tools/fetch_nhanes.ps1

prepare: $(OUT)/prepare.exe
	$(OUT)/prepare.exe $(DATA) $(OUT)/table.csv

train: $(OUT)/train_norms.exe
	$(OUT)/train_norms.exe $(OUT)/table.csv $(OUT)

check: $(OUT)/norms_check.exe
	$(OUT)/norms_check.exe

emit: $(OUT)/emit_eva_norms.exe
	$(OUT)/emit_eva_norms.exe $(EVA_CURVE) $(OUT)/eva_curve.csv $(OUT)/norms_domain.csv

verify: $(OUT)/check_eva_norms.exe
	$(OUT)/check_eva_norms.exe $(OUT)/eva_curve.csv

# Пул доноров: выгрузка в eva и сверка генератора eva с настоящими людьми.
emit_people: $(OUT)/emit_people.exe
	$(OUT)/emit_people.exe $(OUT)/table.csv $(EVA_DIR)/src/eva/body/person/donors.c $(OUT)/people_donors.csv

verify_people: $(OUT)/check_eva_people.exe
	$(OUT)/check_eva_people.exe $(OUT)/table.csv

# ---------------------------------------------------------------------------
# Выученный день организма: VitalDB (открытые данные, CC BY 4.0) — кровь,
# и Sepsis-2019 (PhysioNet, CC BY 4.0) — витальные и кровь вместе.
# ---------------------------------------------------------------------------
fetch_vitaldb:
	powershell -ExecutionPolicy Bypass -File tools/fetch_vitaldb.ps1

fetch_sepsis:
	powershell -ExecutionPolicy Bypass -File tools/fetch_sepsis.ps1

# Дневные состояния пациентов: состояние на конец каждого дня пребывания.
days: $(OUT)/build_day_states.exe
	$(OUT)/build_day_states.exe $(VDB)/clinical_data.csv $(VDB)/lab_data.csv $(OUT)/day_states.csv

# То же для почасовых файлов ОРИТ: день — это 24 строки.
sepsis_days: $(OUT)/build_sepsis_states.exe
	$(OUT)/build_sepsis_states.exe $(SEPSIS_DIR) $(OUT)/sepsis_day_states.csv

# Обучение «день организма»: веса уезжают в дерево eva как данные.
train_day: $(OUT)/train_day_model.exe
	$(OUT)/train_day_model.exe $(OUT)/day_states.csv $(EVA_DAY) $(OUT)/day_model_report.csv \
		delta --only=hb,wbc,plt,gluc,cr --prefix=eva_body_day_learned --window

# Второй шаг: витальные (пульс, давление, ЧДД, SpO₂, температура) и кровь.
train_vitals: $(OUT)/train_day_model.exe
	$(OUT)/train_day_model.exe $(OUT)/sepsis_day_states.csv $(EVA_VITALS) \
		$(OUT)/vitals_report.csv delta --only=HR,SBP,DBP,Resp,O2Sat,Temp \
		--prefix=eva_body_day_learned_vitals --header=eva/body/day/learned/vitals/weights

# Что в данных на самом деле: средний суточный сдвиг по уровню показателя.
drift: $(OUT)/day_drift_stats.exe
	$(OUT)/day_drift_stats.exe $(OUT)/day_states.csv

# Правдоподобность значений: где в таблице вылезло невозможное.
ranges: $(OUT)/scan_ranges.exe
	$(OUT)/scan_ranges.exe $(OUT)/sepsis_day_states.csv HR SBP DBP Resp O2Sat Temp

# Сверка: eva обязана считать тот же сдвиг, что выучен здесь.
verify_day: $(OUT)/check_eva_day.exe
	$(OUT)/check_eva_day.exe $(OUT)/day_probe_states.csv $(OUT)/day_probe_drift.csv \
		$(OUT)/day_probe_states_vitals.csv $(OUT)/day_probe_drift_vitals.csv

$(OUT)/build_day_states.exe: tools/build_day_states.c
	$(CC) $(CFLAGS) tools/build_day_states.c -o $@

$(OUT)/build_sepsis_states.exe: tools/build_sepsis_states.c
	$(CC) $(CFLAGS) tools/build_sepsis_states.c -o $@

$(OUT)/scan_ranges.exe: tools/scan_ranges.c
	$(CC) $(CFLAGS) tools/scan_ranges.c -o $@

$(OUT)/day_drift_stats.exe: tools/day_drift_stats.c
	$(CC) $(CFLAGS) tools/day_drift_stats.c -o $@

$(OUT)/train_day_model.exe: $(SRC)/nn.c $(SRC)/nn.h tools/train_day_model.c
	$(CC) $(CFLAGS) -I $(SRC) $(SRC)/nn.c tools/train_day_model.c -o $@ -lm

$(OUT)/check_eva_day.exe: tools/check_eva_day.c $(EVA_BUILD)/libeva.a
	$(CC) $(CFLAGS) -I $(EVA_DIR)/include -I $(EVA_BUILD)/include -I $(EVA_DIR)/lib/lh/include \
		-I $(EVA_BUILD)/lib/lh/include tools/check_eva_day.c $(EVA_BUILD)/libeva.a \
		$(EVA_BUILD)/lib/lh/liblh.a -o $@

$(OUT):
	mkdir -p $(OUT)

$(OUT)/prepare.exe: $(SRC)/prepare.c | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) $(SRC)/prepare.c $(LH_LIB) -o $@

dump.exe: $(SRC)/dump.c
	$(CC) $(CFLAGS) $(LH_INC) $(SRC)/dump.c $(LH_LIB) -o $@

$(OUT)/train_norms.exe: $(SRC)/nn.c $(SRC)/nn.h $(SRC)/train_norms.c | $(OUT)
	$(CC) $(CFLAGS) -I $(SRC) $(SRC)/nn.c $(SRC)/train_norms.c -o $@

$(OUT)/norms_check.exe: $(SRC)/norms.c $(SRC)/norms.h $(OUT)/norms_weights.c $(SRC)/norms_check.c | $(OUT)
	$(CC) $(CFLAGS) -I $(SRC) $(SRC)/norms.c $(OUT)/norms_weights.c $(SRC)/norms_check.c -o $@

# Выгрузка кривой в eva: веса запекаются в исполняемый файл, поэтому его надо
# пересобирать после каждого обучения.
$(OUT)/emit_eva_norms.exe: $(SRC)/norms.c $(SRC)/norms.h $(OUT)/norms_weights.c tools/emit_eva_norms.c
	$(CC) $(CFLAGS) -I $(SRC) $(SRC)/norms.c $(OUT)/norms_weights.c tools/emit_eva_norms.c -o $@

# Сверка: спрашиваем у eva её норму и сравниваем с CSV обучения.
$(OUT)/check_eva_norms.exe: tools/check_eva_norms.c $(EVA_BUILD)/libeva.a
	$(CC) $(CFLAGS) -I $(EVA_DIR)/include -I $(EVA_BUILD)/include -I $(EVA_DIR)/lib/lh/include \
		-I $(EVA_BUILD)/lib/lh/include tools/check_eva_norms.c $(EVA_BUILD)/libeva.a \
		$(EVA_BUILD)/lib/lh/liblh.a -o $@

# Пул доноров: выгрузка в eva (данные, генерируемый файл).
$(OUT)/emit_people.exe: tools/emit_people.c
	$(CC) $(CFLAGS) tools/emit_people.c -o $@

# Сверка генератора человека в eva: его люди против настоящих.
$(OUT)/check_eva_people.exe: tools/check_eva_people.c $(EVA_BUILD)/libeva.a
	$(CC) $(CFLAGS) -I $(EVA_DIR)/include -I $(EVA_BUILD)/include -I $(EVA_DIR)/lib/lh/include \
		-I $(EVA_BUILD)/lib/lh/include tools/check_eva_people.c $(EVA_BUILD)/libeva.a \
		$(EVA_BUILD)/lib/lh/liblh.a -o $@

# ---------------------------------------------------------------------------
# Слой нормы из публикаций: там, где своего пула в eva нет (дети 0-17 лет и
# насыщение 65+). Границы - из публикаций, а не из измерений.
# ---------------------------------------------------------------------------
emit_published: $(OUT)/emit_eva_published_norms.exe
	$(OUT)/emit_eva_published_norms.exe data/published/published_reference.csv \
		$(EVA_DIR)/src/eva/body/norm/published/data.c $(OUT)/published_norms.csv

$(OUT)/emit_eva_published_norms.exe: tools/emit_eva_published_norms.c
	$(CC) $(CFLAGS) tools/emit_eva_published_norms.c -o $@

# Сколько здоровых помечала бы предварительная граница 95 %: константы модели
# Shapiro 2023 берём из той же эталонной таблицы, что и границы слоя.
false_alarm: $(OUT)/calc_published_false_alarm.exe
	$(OUT)/calc_published_false_alarm.exe data/published/published_reference.csv

$(OUT)/calc_published_false_alarm.exe: tools/calc_published_false_alarm.c
	$(CC) $(CFLAGS) tools/calc_published_false_alarm.c -o $@ -lm

# Детские измерения из набора HAPIN (открытый, без заявки на доступ).
# Конвейер: визиты -> границы месяца -> вердикт по годам -> дневная норма eva.
hapin_children: $(OUT)/emit_hapin_children.exe $(OUT)/emit_hapin_child_bounds.exe \
		$(OUT)/check_hapin_pediatric.exe
	powershell -ExecutionPolicy Bypass -File tools/fetch_hapin.ps1
	$(OUT)/emit_hapin_children.exe data/hapin/HAPIN_Cform_ITT_20230728_unfmt.tab $(OUT)/hapin_children.csv
	$(OUT)/emit_hapin_child_bounds.exe $(OUT)/hapin_children.csv $(OUT)/hapin_child_bounds.csv India
	$(OUT)/check_hapin_pediatric.exe $(OUT)/hapin_children.csv $(OUT)/hapin_child_bounds.csv \
		data/published/published_reference.csv India $(OUT)/hapin_pediatric_verdict.csv

$(OUT)/emit_hapin_children.exe: tools/emit_hapin_children.c
	$(CC) $(CFLAGS) tools/emit_hapin_children.c -o $@

$(OUT)/emit_hapin_child_bounds.exe: tools/emit_hapin_child_bounds.c
	$(CC) $(CFLAGS) tools/emit_hapin_child_bounds.c -o $@ -lm

$(OUT)/check_hapin_pediatric.exe: tools/check_hapin_pediatric.c
	$(CC) $(CFLAGS) tools/check_hapin_pediatric.c -o $@ -lm

# Сверка дерева eva с настоящими детьми: границы берутся из eva, дети - из HAPIN.
check_eva_child: $(OUT)/check_eva_child_norm.exe
	$(OUT)/check_eva_child_norm.exe $(OUT)/hapin_children.csv India

$(OUT)/check_eva_child_norm.exe: tools/check_eva_child_norm.c $(EVA_BUILD)/libeva.a
	$(CC) $(CFLAGS) -I $(EVA_DIR)/include -I $(EVA_BUILD)/include -I $(EVA_DIR)/lib/lh/include \
		-I $(EVA_BUILD)/lib/lh/include tools/check_eva_child_norm.c $(EVA_BUILD)/libeva.a \
		$(EVA_BUILD)/lib/lh/liblh.a -o $@

# Пул детей в дерево eva: дневное дыхание и насыщение настоящих детей (HAPIN).
# Качество замера - значение внутри опубликованной полосы года; вердикт по годам
# берётся из того же файла, что и для детской нормы.
emit_child: $(OUT)/emit_eva_awake_child.exe
	$(OUT)/emit_eva_awake_child.exe $(OUT)/hapin_children.csv $(OUT)/hapin_pediatric_verdict.csv \
		$(EVA_DIR)/src/eva/body/person/awake_child/data.c $(OUT)/awake_child_pool.csv India

$(OUT)/emit_eva_awake_child.exe: tools/emit_eva_awake_child.c
	$(CC) $(CFLAGS) tools/emit_eva_awake_child.c -o $@

# Кривая течения инфекции: лихорадка и лейкоцитоз по дням болезни из Sepsis-2019,
# плюс дрейф контроля (те же пациенты без метки) - из него получается шаг болезни.
# Отбор fresh: значение измерено именно в эти дни, иначе перенесённое значение
# тянет разницу к нулю.
# Пятый файл - ось тяжести: связь лихорадки с орган-дисфункцией (баллы SOFA-4).
emit_curve: $(OUT)/emit_eva_infection_curve.exe
	$(OUT)/emit_eva_infection_curve.exe $(OUT)/sepsis_day_states.csv $(OUT)/infection_curve.csv \
		$(EVA_DIR)/src/eva/body/infection/curve/data.c fresh $(OUT)/sofa_axis.csv

$(OUT)/emit_eva_infection_curve.exe: tools/emit_eva_infection_curve.c
	$(CC) $(CFLAGS) tools/emit_eva_infection_curve.c -o $@ -lm

# Орган-дисфункция в теле eva: балл SOFA-4 по дням болезни и измеренный
# суточный шаг каждого показателя (движение болезни минус дрейф среды). Шаги
# давления меряются для сверки связи MAP с давлением: шага MAP в дерево нет.
emit_dysfunction: $(OUT)/emit_eva_infection_dysfunction.exe
	$(OUT)/emit_eva_infection_dysfunction.exe $(OUT)/sepsis_day_states.csv $(OUT)/dysfunction.csv \
		$(EVA_DIR)/src/eva/body/infection/dysfunction/data.c

$(OUT)/emit_eva_infection_dysfunction.exe: tools/emit_eva_infection_dysfunction.c
	$(CC) $(CFLAGS) tools/emit_eva_infection_dysfunction.c -o $@ -lm

# Правило сепсиса eva против клинической метки Sepsis-2019: на сколько дней
# наше правило срабатывает раньше или позже диагноза.
verify_sepsis: $(OUT)/check_eva_sepsis.exe
	$(OUT)/check_eva_sepsis.exe $(OUT)/sepsis_day_states.csv $(OUT)/sepsis_rule.csv

$(OUT)/check_eva_sepsis.exe: tools/check_eva_sepsis.c $(EVA_BUILD)/libeva.a
	$(CC) $(CFLAGS) -I $(EVA_DIR)/include -I $(EVA_BUILD)/include -I $(EVA_DIR)/lib/lh/include \
		-I $(EVA_BUILD)/lib/lh/include tools/check_eva_sepsis.c $(EVA_BUILD)/libeva.a \
		$(EVA_BUILD)/lib/lh/liblh.a -o $@ -lm

# ---------------------------------------------------------------------------
# MIMIC-IV (PhysioNet, доступ по DUA): дневные состояния тела и измерение
# того, что делает лечение. Демо-набор открыт, полный - по соглашению.
# ---------------------------------------------------------------------------
fetch_mimic:
	powershell -ExecutionPolicy Bypass -File tools/fetch_mimic.ps1

# Дневные состояния тела из MIMIC-IV: та же схема, что у Sepsis-2019, плюс
# лечение (антибиотики, вазопрессоры, вентиляция), инфекция и исход.
mimic_states: $(OUT)/build_mimic_states.exe
	$(OUT)/build_mimic_states.exe $(MIMIC) $(OUT)/mimic_states.csv

$(OUT)/build_mimic_states.exe: tools/build_mimic_states.c
	$(CC) $(CFLAGS) tools/build_mimic_states.c -o $@ -lz

# Измерение: балл SOFA-4 по дням, момент начала сепсиса по правилу eva,
# группы по времени антибиотика, траектория по относительным дням, полосы
# тяжести и разрешение.
#
# Когорта для измерения лечения: инфекция (антибиотик или положительный
# посев) и балл SOFA-4 не меньше двух; точка отсчёта - день, когда у тела
# впервые появилась органная дисфункция по правилу eva.
verify_treatment: $(OUT)/check_eva_treatment.exe
	$(OUT)/check_eva_treatment.exe $(OUT)/mimic_states.csv $(OUT)/mimic_patients.csv \
		$(OUT)/mimic_summary.csv $(OUT)/mimic_bands.csv

$(OUT)/check_eva_treatment.exe: tools/check_eva_treatment.c $(SRC)/sofa.h
	$(CC) $(CFLAGS) -I $(SRC) tools/check_eva_treatment.c -o $@ -lm

# Полнота шести компонентов SOFA в собранных состояниях MIMIC-IV: сколько
# строк закрывают все компоненты, как распределяется полная шкала и что
# добавляют ЦНС и дыхание к SOFA-4.
sofa6: $(OUT)/sofa6_coverage.exe
	$(OUT)/sofa6_coverage.exe $(OUT)/mimic_states.csv $(OUT)/sofa6_coverage.txt \
		$(OUT)/sofa6_rows.csv

$(OUT)/sofa6_coverage.exe: tools/sofa6_coverage.c $(SRC)/sofa.h
	$(CC) $(CFLAGS) -I $(SRC) tools/sofa6_coverage.c -o $@

# Дневная норма eva: дыхание и насыщение взрослых плюс детская полоса из HAPIN -
# та, где опубликованная граница помечает больше здоровых детей, чем измеренная.
emit_day: $(OUT)/emit_eva_day_norms.exe
	$(OUT)/emit_eva_day_norms.exe $(OUT)/ring_labels.csv $(OUT)/uprm_pool.csv $(OUT)/resp_pool.csv \
		$(EVA_DIR)/src/eva/body/norm/day/data.c $(OUT)/eva_day_norms.csv 18 78 64 \
		$(OUT)/hapin_pediatric_verdict.csv

$(OUT)/emit_eva_day_norms.exe: tools/emit_eva_day_norms.c
	$(CC) $(CFLAGS) tools/emit_eva_day_norms.c -o $@

# ---------------------------------------------------------------------------
# Опубликованные массы органов: таблицы вскрытий (Bell et al. 2022) для
# взрослых и уравнения по возрасту (PBPK 2023) для детей. Числа - в дерево
# eva, сверка - против источника и на настоящих пациентах VitalDB.
# ---------------------------------------------------------------------------
emit_organ_mass: $(OUT)/emit_eva_organ_mass.exe
	$(OUT)/emit_eva_organ_mass.exe $(ORGANS)/bell2022.csv $(ORGANS)/pbpk_equations.csv \
		$(EVA_ORGAN_MASS)

$(OUT)/emit_eva_organ_mass.exe: tools/emit_eva_organ_mass.c
	$(CC) $(CFLAGS) tools/emit_eva_organ_mass.c -o $@

# Сверка: дерево против источника (0 расхождений) и модель на 6388 случаях
# VitalDB: покрытие, распределение масс, связь с массой тела, расхождение
# двух опубликованных источников.
verify_organ_mass: $(OUT)/check_eva_organ_mass.exe
	$(OUT)/check_eva_organ_mass.exe $(VDB)/clinical_data.csv $(ORGANS)/bell2022.csv \
		$(ORGANS)/pbpk_equations.csv $(OUT)/organ_mass_report.txt $(OUT)/organ_mass_cases.csv

$(OUT)/check_eva_organ_mass.exe: tools/check_eva_organ_mass.c $(EVA_BUILD)/libeva.a
	$(CC) $(CFLAGS) -I $(EVA_DIR)/include -I $(EVA_BUILD)/include -I $(EVA_DIR)/lib/lh/include \
		-I $(EVA_BUILD)/lib/lh/include tools/check_eva_organ_mass.c $(EVA_BUILD)/libeva.a \
		$(EVA_BUILD)/lib/lh/liblh.a -o $@ -lm

# ---------------------------------------------------------------------------
# CinC Challenge 2012 (PhysioNet, открытый доступ): 12 000 коек ОРИТ, первые
# 48 часов пребывания. В файлах исходов уже посчитан официальный SOFA
# (Ferreira 2001) - это независимая опубликованная величина, с ней сверяется
# наш счёт. Ни анкета, ни соглашение не нужны.
# ---------------------------------------------------------------------------
CINC ?= data/cinc2012

fetch_cinc:
	powershell -ExecutionPolicy Bypass -File tools/fetch_cinc.ps1

# Дневные состояния тела: своя строка на день, балл SOFA-6 по дням и по окну.
# Наборов три: set-c лежит рядом, но его архив раньше был обрезан, и в конвейер
# он не попадал. Теперь в нём 4 000 пребываний с исходами.
cinc_states: $(OUT)/build_cinc2012_states.exe
	$(OUT)/build_cinc2012_states.exe $(OUT)/cinc_states.csv \
		$(CINC)/set-a $(CINC)/Outcomes-a.txt $(CINC)/set-b $(CINC)/Outcomes-b.txt \
		$(CINC)/set-c $(CINC)/Outcomes-c.txt

# Сверка: наш SOFA против официального по каждой койке.
cinc_sofa: $(OUT)/check_cinc2012_sofa.exe
	$(OUT)/check_cinc2012_sofa.exe $(OUT)/cinc_states.csv $(OUT)/cinc_sofa_report.txt \
		$(OUT)/cinc_sofa_rows.csv $(CINC)/Outcomes-a.txt $(CINC)/Outcomes-b.txt \
		$(CINC)/Outcomes-c.txt

$(OUT)/build_cinc2012_states.exe: tools/build_cinc2012_states.c $(SRC)/sofa.h
	$(CC) $(CFLAGS) -I $(SRC) tools/build_cinc2012_states.c -o $@

$(OUT)/check_cinc2012_sofa.exe: tools/check_cinc2012_sofa.c
	$(CC) $(CFLAGS) -I $(SRC) tools/check_cinc2012_sofa.c -o $@ -lm

# ---------------------------------------------------------------------------
# eICU-CRD Demo v2.0 (PhysioNet, открытый доступ): 2 500 коек ОРИТ, 20
# больниц. Второй открытый источник для конвейера SOFA-6.
# ---------------------------------------------------------------------------
EICU ?= data/eicu_crd_demo

fetch_eicu:
	powershell -ExecutionPolicy Bypass -File tools/fetch_eicu.ps1

eicu_states: $(OUT)/build_eicu_states.exe
	$(OUT)/build_eicu_states.exe $(EICU) $(OUT)/eicu_states.csv

$(OUT)/build_eicu_states.exe: tools/build_eicu_states.c $(SRC)/sofa.h
	$(CC) $(CFLAGS) -I $(SRC) tools/build_eicu_states.c -o $@ -lz

# Сверка: наш SOFA-6 против настоящих исходов (смерть в больнице) и против
# балла APACHE IV, посчитанного организаторами набора.
eicu_sofa: $(OUT)/check_eicu_sofa.exe
	$(OUT)/check_eicu_sofa.exe $(OUT)/eicu_states.csv $(OUT)/eicu_sofa_report.txt \
		$(OUT)/eicu_sofa_rows.csv

$(OUT)/check_eicu_sofa.exe: tools/check_eicu_sofa.c
	$(CC) $(CFLAGS) -I $(SRC) tools/check_eicu_sofa.c -o $@ -lm

# ---------------------------------------------------------------------------
# Лечение: что лечение делает с телом. Измеряется на eICU-CRD Demo v2.0
# (2 478 пребываний, 372 с инфекцией) и кладётся в дерево eva кирпичом
# eva/body/treatment. Числа в дерево идут только генератором.
# ---------------------------------------------------------------------------
eicu_treatment: $(OUT)/check_eva_treatment.exe
	$(OUT)/check_eva_treatment.exe $(OUT)/eicu_states.csv $(OUT)/eicu_treatment_patients.csv \
		$(OUT)/eicu_treatment_summary.csv $(OUT)/eicu_treatment_dists.csv

emit_treatment: $(OUT)/emit_eva_treatment.exe
	$(OUT)/emit_eva_treatment.exe $(OUT)/eicu_treatment_summary.csv $(EVA_TREATMENT) \
		$(OUT)/eva_treatment_report.txt

$(OUT)/emit_eva_treatment.exe: tools/emit_eva_treatment.c
	$(CC) $(CFLAGS) tools/emit_eva_treatment.c -o $@

# Исход как функция состояния: риск смерти по нашему SOFA (AUC, калибровка,
# перенос модели между наборами, длительность пребывания по полосам).
outcome_risk: $(OUT)/check_outcome_risk.exe
	$(OUT)/check_outcome_risk.exe $(OUT)/cinc_sofa_rows.csv $(OUT)/eicu_sofa_rows.csv \
		$(OUT)/cinc_states.csv $(OUT)/eicu_states.csv $(OUT)/outcome_risk_report.txt

$(OUT)/check_outcome_risk.exe: tools/check_outcome_risk.c
	$(CC) $(CFLAGS) -I $(SRC) tools/check_outcome_risk.c -o $@ -lm

# ---------------------------------------------------------------------------
# Исход пребывания: риск смерти по состоянию тела и сутки пребывания.
# Модель обучается на CinC 2012 (там есть исход), проверяется на eICU;
# коэффициенты и таблицы ложатся в дерево eva.
# ---------------------------------------------------------------------------
# Дни под риском из eICU: момент смерти известен (смещение выписки у умерших),
# поэтому горизонт измеряется здесь, а не в CinC.
eicu_hazard: $(OUT)/build_eicu_hazard.exe
	$(OUT)/build_eicu_hazard.exe $(EICU) $(OUT)/eicu_states.csv $(OUT)/eicu_hazard.csv \
		$(OUT)/eicu_hazard_report.txt

$(OUT)/build_eicu_hazard.exe: tools/build_eicu_hazard.c
	$(CC) $(CFLAGS) tools/build_eicu_hazard.c -o $@ -lz

emit_outcome: $(OUT)/emit_eva_outcome.exe
	$(OUT)/emit_eva_outcome.exe $(OUT)/cinc_sofa_rows.csv $(OUT)/eicu_sofa_rows.csv \
		$(OUT)/cinc_states.csv $(OUT)/eicu_states.csv $(EVA_OUTCOME) \
		$(OUT)/outcome_rows.csv $(OUT)/outcome_emit_report.txt $(OUT)/eicu_hazard.csv \
		$(OUT)/outcome_hazard_rows.csv

$(OUT)/emit_eva_outcome.exe: tools/emit_eva_outcome.c tools/outcome_common.h
	$(CC) $(CFLAGS) -I $(SRC) tools/emit_eva_outcome.c -o $@ -lm

# Сверка: дерево eva против этого же расчёта на настоящих пребываниях.
check_eva_outcome: $(OUT)/check_eva_outcome.exe
	$(OUT)/check_eva_outcome.exe $(OUT)/outcome_rows.csv $(OUT)/cinc_states.csv \
		$(OUT)/eicu_states.csv $(OUT)/check_eva_outcome_report.txt $(OUT)/outcome_hazard_rows.csv

$(OUT)/check_eva_outcome.exe: tools/check_eva_outcome.c tools/outcome_common.h \
		$(EVA_BUILD)/libeva.a
	$(CC) $(CFLAGS) -I $(SRC) -I $(EVA_DIR)/include -I $(EVA_BUILD)/include \
		-I $(EVA_DIR)/lib/lh/include -I $(EVA_BUILD)/lib/lh/include \
		tools/check_eva_outcome.c $(EVA_BUILD)/libeva.a $(EVA_BUILD)/lib/lh/liblh.a -o $@ -lm

# ---------------------------------------------------------------------------
# Динамика тела: внутрисуточный разброс показателей и измеренная связь
# давления с MAP. Источник - eICU-CRD Demo v2.0: там MAP меряют рядом с
# давлением у одного и того же пациента, и витальные идут почасово.
# ---------------------------------------------------------------------------
probe_dynamics: $(OUT)/probe_eicu_dynamics.exe
	$(OUT)/probe_eicu_dynamics.exe $(EICU) $(OUT)/eicu_dynamics_probe.txt

$(OUT)/probe_eicu_dynamics.exe: tools/probe_eicu_dynamics.c
	$(CC) $(CFLAGS) tools/probe_eicu_dynamics.c -o $@ -lz

emit_dynamics: $(OUT)/emit_eva_dynamics.exe
	$(OUT)/emit_eva_dynamics.exe $(EICU) $(EVA_DYNAMICS) $(EVA_DYNAMICS_MAP) \
		$(OUT)/eva_dynamics_report.txt $(OUT)/eva_dynamics_amplitude.csv \
		$(OUT)/eva_dynamics_map_rows.csv $(OUT)/eva_dynamics_map_step_rows.csv

$(OUT)/emit_eva_dynamics.exe: tools/emit_eva_dynamics.c
	$(CC) $(CFLAGS) -I $(SRC) tools/emit_eva_dynamics.c -o $@ -lz

# Сверка: дерево eva против этого же расчёта.
check_eva_dynamics: $(OUT)/check_eva_dynamics.exe
	$(OUT)/check_eva_dynamics.exe $(OUT)/eva_dynamics_amplitude.csv \
		$(OUT)/eva_dynamics_map_rows.csv $(OUT)/eva_dynamics_map_step_rows.csv \
		$(OUT)/check_eva_dynamics_report.txt

$(OUT)/check_eva_dynamics.exe: tools/check_eva_dynamics.c $(EVA_BUILD)/libeva.a
	$(CC) $(CFLAGS) -I $(EVA_DIR)/include -I $(EVA_BUILD)/include \
		-I $(EVA_DIR)/lib/lh/include -I $(EVA_BUILD)/lib/lh/include \
		tools/check_eva_dynamics.c $(EVA_BUILD)/libeva.a $(EVA_BUILD)/lib/lh/liblh.a -o $@ -lm

# ---------------------------------------------------------------------------
# Sleep-EDF: сверка локальных записей с официальными суммами PhysioNet.
# Основание для "недостаёт" — файл SHA256SUMS.txt (он полный), размеры берутся
# из HTML-листингов каталогов. Ничего не скачивает, только считает SHA-256.
# ---------------------------------------------------------------------------
SLEEP_DIR ?= data/sleep
SLEEP_SUMS := $(SLEEP_DIR)/sleep-edfx-1.0.0-SHA256SUMS.txt
SLEEP_INDEX_LIST := $(SLEEP_DIR)/index_list.txt

sleep_edf_check: $(OUT)/check_sleep_edf.exe
	$(OUT)/check_sleep_edf.exe $(SLEEP_SUMS) $(SLEEP_INDEX_LIST) $(SLEEP_DIR) \
		$(OUT)/sleep_edf_check_report.txt $(OUT)/sleep_edf_missing_urls.txt

$(OUT)/check_sleep_edf.exe: tools/check_sleep_edf.c
	$(CC) $(CFLAGS) tools/check_sleep_edf.c -o $@

clean:
	rm -f prepare.exe train_norms.exe norms_check.exe dump.exe dbg.exe test_nn.exe
	rm -f $(OUT)/prepare.exe $(OUT)/train_norms.exe $(OUT)/norms_check.exe
	rm -f $(OUT)/emit_eva_norms.exe $(OUT)/check_eva_norms.exe
	rm -f $(OUT)/emit_people.exe $(OUT)/check_eva_people.exe
	rm -f $(OUT)/build_day_states.exe $(OUT)/day_drift_stats.exe $(OUT)/train_day_model.exe
	rm -f $(OUT)/build_sepsis_states.exe $(OUT)/scan_ranges.exe
	rm -f $(OUT)/emit_eva_published_norms.exe $(OUT)/calc_published_false_alarm.exe
	rm -f $(OUT)/emit_hapin_children.exe $(OUT)/check_hapin_pediatric.exe
	rm -f $(OUT)/emit_hapin_child_bounds.exe $(OUT)/emit_eva_day_norms.exe
	rm -f $(OUT)/emit_eva_awake_child.exe
	rm -f $(OUT)/emit_eva_infection_curve.exe
	rm -f $(OUT)/emit_eva_infection_dysfunction.exe
	rm -f $(OUT)/check_eva_sepsis.exe
	rm -f $(OUT)/build_mimic_states.exe $(OUT)/check_eva_treatment.exe
	rm -f $(OUT)/sofa6_coverage.exe
	rm -f $(OUT)/emit_eva_organ_mass.exe $(OUT)/check_eva_organ_mass.exe
	rm -f $(OUT)/build_cinc2012_states.exe $(OUT)/check_cinc2012_sofa.exe
	rm -f $(OUT)/build_eicu_states.exe $(OUT)/check_eicu_sofa.exe
	rm -f $(OUT)/check_outcome_risk.exe
	rm -f $(OUT)/emit_eva_outcome.exe $(OUT)/check_eva_outcome.exe
	rm -f $(OUT)/build_eicu_hazard.exe
	rm -f $(OUT)/probe_eicu_dynamics.exe $(OUT)/emit_eva_dynamics.exe $(OUT)/check_eva_dynamics.exe
	rm -f $(OUT)/read_wb_json.exe $(OUT)/build_world_panel.exe $(OUT)/emit_eva_world_country.exe
	rm -f $(OUT)/concern_outcomes.exe
	rm -f $(OUT)/zip_list.exe $(OUT)/zip_extract.exe
	rm -f $(OUT)/xlsx_rows.exe

# ---------------------------------------------------------------------------
# Болезни настоящих людей: распространённость по полу и возрасту и проверка
# подписи (диабет -> глюкоза, гипертония -> давление, печень -> фосфатаза).
# Модули болезней (MCQ, DIQ, BPQ) качаются вместе с остальными NHANES.
# ---------------------------------------------------------------------------
measure_disease: $(OUT)/measure_nhanes_disease.exe
	$(OUT)/measure_nhanes_disease.exe data/nhanes > $(OUT)/disease_report.txt

$(OUT)/measure_nhanes_disease.exe: tools/measure_nhanes_disease.c
	$(CC) $(CFLAGS) $(LH_INC) tools/measure_nhanes_disease.c $(LH_LIB) -o $@

# ---------------------------------------------------------------------------
# Выгрузка в дерево eva: болезни человека - совместная распространённость по
# полу и полосам возраста и пулы больных с их измеренными значениями.
# ---------------------------------------------------------------------------
emit_disease: $(OUT)/emit_eva_body_disease.exe | $(OUT)
	$(OUT)/emit_eva_body_disease.exe $(DATA) $(EVA_DISEASE) $(OUT)/disease_pool.csv \
		> $(OUT)/disease_emit.log

$(OUT)/emit_eva_body_disease.exe: tools/emit_eva_body_disease.c | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) tools/emit_eva_body_disease.c $(LH_LIB) -lm -o $@

# ---------------------------------------------------------------------------
# Слой мира: страна по данным World Bank (открытый API, без ключа и без
# соглашения). JSON разбирает кирпич lh/core/web/json, CSV пишется свой по
# RFC 4180, сводная панель стран и
# выгрузка в дерево eva. Год измерения едет вместе со значением: год 0 означает
# "не измерено", и таких значений не выдумывается.
# ---------------------------------------------------------------------------
WORLD    ?= data/world
WB_CODES := NY.GDP.PCAP.CD SP.POP.TOTL FP.CPI.TOTL.ZG SL.UEM.TOTL.ZS GC.TAX.TOTL.GD.ZS \
	SH.XPD.CHEX.PC.CD SH.XPD.GHED.PC.CD SH.XPD.OOPC.CH.ZS SH.MED.BEDS.ZS SH.MED.PHYS.ZS
WB_PANELS := $(foreach code,$(WB_CODES),$(OUT)/wb_$(code).csv)

fetch_world:
	powershell -ExecutionPolicy Bypass -File tools/fetch_world_bank.ps1

# JSON -> CSV: панель показателя и справочник стран.
world_panels: $(OUT)/wb_countries.csv $(WB_PANELS)

$(OUT)/wb_countries.csv: $(WORLD)/countries.json $(OUT)/read_wb_json.exe
	$(OUT)/read_wb_json.exe countries $< $@

$(OUT)/wb_%.csv: $(WORLD)/indicator_%.json $(OUT)/read_wb_json.exe
	$(OUT)/read_wb_json.exe panel $< $@

$(OUT)/read_wb_json.exe: tools/read_wb_json.c tools/wb_csv.h | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) tools/read_wb_json.c $(LH_LIB) -o $@

# Сводная панель (страна и год) и полнота показателей по годам.
world_panel: $(OUT)/build_world_panel.exe $(OUT)/wb_countries.csv $(WB_PANELS)
	$(OUT)/build_world_panel.exe $(OUT)/wb_countries.csv $(WB_PANELS) \
		$(OUT)/world_panel.csv $(OUT)/world_completeness.csv

$(OUT)/build_world_panel.exe: tools/build_world_panel.c tools/wb_csv.h | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) tools/build_world_panel.c $(LH_LIB) -o $@

# Выгрузка в дерево eva: страна, регион, доходная группа, показатели.
emit_world: $(OUT)/emit_eva_world_country.exe $(OUT)/wb_countries.csv $(WB_PANELS)
	$(OUT)/emit_eva_world_country.exe $(OUT)/wb_countries.csv $(WB_PANELS) \
		$(EVA_DIR)/src/eva/world/country/data.c $(EVA_DIR)/src/eva/world/region/data.c \
		$(EVA_DIR)/src/eva/world/income/data.c $(EVA_DIR)/src/eva/world/indicator/data.c

$(OUT)/emit_eva_world_country.exe: tools/emit_eva_world_country.c tools/wb_csv.h | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) tools/emit_eva_world_country.c $(LH_LIB) -o $@ -lm

# ---------------------------------------------------------------------------
# CONCERN (PhysioNet, доступ по соглашению DUA 1.5.0): исходы госпитализаций
# по полосам возраста. Одна строка набора - одна госпитализация; возраст в
# наборе уже полосами (2 = 15-24 ... 10 = 90+), поэтому полосы не наши, а
# набора. Реадмиссия считается от выписанных живыми.
# ---------------------------------------------------------------------------
CONCERN ?= data/concern

concern_outcomes: $(OUT)/concern_outcomes.exe | $(OUT)
	$(OUT)/concern_outcomes.exe $(CONCERN)/concern_deidentified_release_20260724.csv \
		$(OUT)/concern_bands.csv

$(OUT)/concern_outcomes.exe: tools/concern_outcomes.c | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) tools/concern_outcomes.c $(LH_LIB) -o $@

# ---------------------------------------------------------------------------
# ZIP через кирпич lh/core/zip: список архива и выборочная распаковка. Своего
# разбора формата и zlib у них больше нет. zip_walk и zip_get_local остаются на
# своём разборе: они идут по локальным заголовкам обрезанного архива HealthRing
# (2,5 ГБ), а кирпич требует, чтобы данные члена помещались в архив целиком.
# ---------------------------------------------------------------------------
$(OUT)/zip_list.exe: tools/zip_list.c tools/zip_common.h | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) tools/zip_list.c $(LH_LIB) -o $@

$(OUT)/zip_extract.exe: tools/zip_extract.c tools/zip_common.h | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) tools/zip_extract.c $(LH_LIB) -o $@

# ---------------------------------------------------------------------------
# Книга Excel (.xlsx) в CSV: архив читает lh/core/zip, части распаковывает
# lh_zip_inflate_try_entry, XML разбирает lh/core/web/xml, ячейки и общие
# строки отдаёт lh/core/xlsx. Распаковывать книгу снаружи (7z) больше не нужно.
# ---------------------------------------------------------------------------
$(OUT)/xlsx_rows.exe: tools/xlsx_rows.c tools/zip_common.h | $(OUT)
	$(CC) $(CFLAGS) $(LH_INC) tools/xlsx_rows.c $(LH_LIB) -o $@
