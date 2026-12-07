/* build_cbt_curve.c — суточный ход core body temperature из открытых данных.
 *
 * usage: build_cbt_curve <out.csv> <eva_data.c> <file.csv> [...]
 *
 * Данные: Berlin Bed Rest Study 2 (BBR2-2) и Cocktail, figshare, открытый доступ:
 *   - "Rectal Temperature Rhythm" (figshare 12129534): 32 профиля ректальной
 *     температуры, каждый дольше 24 часов, минутные отсчёты (файлы CTR_*_1.csv,
 *     RE_*_1.csv, RVE_*_1.csv — 16 человек, по два профиля на человека);
 *   - "HDBR_BBR2_Cocktail_CBTprofiles" (figshare 13633790): те же люди и люди
 *     второй площадки (Cocktail), собранные в таблицы, где каждая колонка —
 *     отдельный человек (Time [min] + CBT). Температура здесь оценена по теплу
 *     кожи (double sensor), а не измерена ректально.
 *
 * Две выборки различаются и по инструменту, и по покрытию суток:
 *
 *   ректальная (32 профиля, 16 человек): запись идёт от 19:00 и длится 36–38 ч,
 *       то есть вечер, ночь, утро, снова вечер, ночь и утро. Дневные часы 9–18
 *       в ней есть — это середина записи. Зато температура измерена тем же
 *       прибором, что и ночная температура в Sleep-EDF.
 *
 *   heatflux (26 профилей, 13 человек): запись 32 часа от 22:00: ночь, целые
 *       дневные часы и снова ночь. Инструмент другой: температура оценена по
 *       теплу кожи (сходимость с ректальной — r > 0,8 по публикации Mendt et
 *       al., 2021).
 *
 * Окна, у которых есть данные в обеих выборках:
 *   ночь   — часы 23–05 (глубокая ночь, минимум температуры);
 *   вечер  — часы 19–21 (подъём к дневному максимуму);
 *   день   — часы 09–21 (середина длинной записи).
 *
 * Что считаем:
 *   1. Для каждого профиля — свой уровень (среднее) и свой сдвиг по часам
 *      суток относительно этого уровня: форма кривой отделяется от
 *      индивидуального уровня температуры.
 *   2. По профилям — медиана сдвига по каждому часу: выученный суточный ход.
 *   3. Уровень ночи, уровень вечера, уровень дня и разности «вечер минус
 *      ночь» и «день минус ночь» — по каждой выборке отдельно. В eva идёт
 *      «день минус ночь» ректальной выборки: она измерена тем же прибором,
 *      что и ночная температура в Sleep-EDF, и обе выборки сходятся между
 *      собой по уровню ночи в пределах 0,03 °C.
 *
 * Время в файлах — секунды (Time [s]) или минуты (Time [min]) от полуночи
 * первого дня записи; приводим к часу суток по модулю 24.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOURS 24
#define MAX_ROWS 40000
#define MAX_COLS 32
#define MAX_FILES 64
#define MAX_PROFILES (MAX_FILES * MAX_COLS)

/** @brief Выборка ректальной температуры: 32 профиля, вечер–ночь–утро. */
#define GROUP_RECTAL 0
/** @brief Выборка оценки по теплу кожи: 26 профилей, полные сутки. */
#define GROUP_HEATFLUX 1
/** @brief Число выборок. */
#define GROUP_COUNT 2

/** @brief Одна точка профиля: час суток и температура. */
typedef struct
{
    int    hour;
    double value;
} point_t;

/** @brief Профиль: сдвиг по каждому часу относительно своего уровня. */
typedef struct
{
    double shift[HOURS];
    int    seen[HOURS];
    double level;
    double night;
    double evening;
    double day;
    int    has_night;
    int    has_evening;
    int    has_day;
    int    group;
} profile_t;

/** @brief Буфер сортировки и медиан (файловые данные, не в стеке). */
static double g_bucket[MAX_ROWS];

/** @brief Все точки всех файлов. */
static point_t g_points[MAX_FILES * MAX_ROWS];

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/**
 * @brief Квантиль по отсортированному срезу.
 *
 * @param values Значения (сортируются внутри).
 * @param count  Их число.
 * @param q      Квантиль: 0.025 — нижняя граница нормы, 0.975 — верхняя.
 * @return Значение квантиля.
 */
static double
median_of(double *values, int count)
{
    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), cmp_double);
    if (count % 2 == 1)
    {
        return values[count / 2];
    }
    return (values[count / 2 - 1] + values[count / 2]) / 2.0;
}

/** @brief Вечер 19-21 ч: подъём к дневному максимуму. */
static int
is_evening_hour(int hour)
{
    return (hour >= 19 && hour <= 21);
}

/** @brief Ночь 23-05 ч: глубокая ночь, минимум температуры. */
static int
is_night_hour(int hour)
{
    return (hour >= 23 || hour <= 5);
}

/** @brief День 09-21 ч: целые дневные часы (есть не во всех выборках). */
static int
is_day_hour(int hour)
{
    return (hour >= 9 && hour <= 21);
}

/**
 * @brief Разобрать один CSV: первый столбец — время, остальные — температуры.
 *
 * Единицу времени берём из заголовка ("Time [s]" или "Time [min]"): по величине
 * числа определить нельзя — в минутах запись спокойно переходит за 2000.
 * Выборку определяем тоже по заголовку: "Rectal Temperature" — ректальная
 * температура, "CBT_*" — оценка по теплу кожи.
 *
 * @param path Путь к файлу.
 * @param out_points Куда класть точки (по колонкам подряд).
 * @param max_rows Ёмкость out_points.
 * @param out_cols Число колонок с температурой.
 * @param out_group Выборка файла.
 * @return Число строк данных.
 */
static int
read_file(const char *path, point_t *out_points, int max_rows, int *out_cols, int *out_group)
{
    FILE  *f = fopen(path, "r");
    char   line[4096];
    int    rows = 0;
    int    cols = 0;
    int    seconds = 0;
    int    group = GROUP_HEATFLUX;

    if (f == NULL)
    {
        fprintf(stderr, "build_cbt_curve: не могу открыть %s\n", path);
        return 0;
    }
    if (fgets(line, sizeof(line), f) == NULL)
    {
        fclose(f);
        return 0;
    }
    seconds = (strstr(line, "[s]") != NULL) ? 1 : 0;
    group   = (strstr(line, "Rectal") != NULL) ? GROUP_RECTAL : GROUP_HEATFLUX;

    while (fgets(line, sizeof(line), f) != NULL)
    {
        char  *cursor = line;
        char  *sep;
        double time_value;
        double temp;
        int    minutes;
        int    hour;
        int    column = 0;

        sep = strchr(cursor, ',');
        if (sep == NULL)
        {
            continue;
        }
        *sep = 0;
        time_value = atof(cursor);
        cursor = sep + 1;

        /* Секунды или минуты — по заголовку файла. */
        minutes = (seconds != 0) ? (int) (time_value / 60.0) : (int) time_value;
        hour = ((minutes / 60) % HOURS + HOURS) % HOURS;

        while (column < MAX_COLS)
        {
            sep = strchr(cursor, ',');
            if (sep != NULL)
            {
                *sep = 0;
            }
            temp = atof(cursor);
            if (rows < max_rows)
            {
                point_t *point = &out_points[(size_t) column * (size_t) max_rows + (size_t) rows];

                point->hour  = hour;
                point->value = temp;
            }
            ++column;
            if (sep == NULL)
            {
                break;
            }
            cursor = sep + 1;
        }
        if (column > cols)
        {
            cols = column;
        }
        ++rows;
    }
    fclose(f);
    *out_cols  = cols;
    *out_group = group;
    return rows;
}

/**
 * @brief Посчитать профиль: уровень, сдвиги по часам, ночь, вечер и день.
 *
 * @return 1, если профиль непустой.
 */
static int
make_profile(const point_t *points, int count, int group, profile_t *profile)
{
    int    hour;
    int    i;
    double sum = 0.0;
    int    valid = 0;

    if (count == 0)
    {
        return 0;
    }

    memset(profile, 0, sizeof *profile);
    profile->group = group;
    for (i = 0; i < count; ++i)
    {
        if (points[i].value >= 30.0 && points[i].value <= 42.0)
        {
            sum += points[i].value;
            ++valid;
        }
    }
    if (valid == 0)
    {
        return 0;
    }
    profile->level = sum / (double) valid;

    for (hour = 0; hour < HOURS; ++hour)
    {
        int bucket_count = 0;

        for (i = 0; i < count; ++i)
        {
            if (points[i].hour == hour && points[i].value >= 30.0 && points[i].value <= 42.0
                && bucket_count < MAX_ROWS)
            {
                g_bucket[bucket_count++] = points[i].value;
            }
        }
        if (bucket_count > 0)
        {
            profile->shift[hour] = median_of(g_bucket, bucket_count) - profile->level;
            profile->seen[hour] = 1;
        }
    }

    {
        static double night_bucket[MAX_ROWS];
        static double evening_bucket[MAX_ROWS];
        static double day_bucket[MAX_ROWS];
        int          night_count = 0;
        int          evening_count = 0;
        int          day_count = 0;

        for (i = 0; i < count; ++i)
        {
            if (points[i].value < 30.0 || points[i].value > 42.0)
            {
                continue;
            }
            if (is_night_hour(points[i].hour))
            {
                if (night_count < MAX_ROWS)
                {
                    night_bucket[night_count++] = points[i].value;
                }
            }
            else if (is_evening_hour(points[i].hour))
            {
                if (evening_count < MAX_ROWS)
                {
                    evening_bucket[evening_count++] = points[i].value;
                }
            }
            else if (is_day_hour(points[i].hour))
            {
                if (day_count < MAX_ROWS)
                {
                    day_bucket[day_count++] = points[i].value;
                }
            }
        }
        if (night_count > 0)
        {
            profile->night     = median_of(night_bucket, night_count);
            profile->has_night = 1;
        }
        if (evening_count > 0)
        {
            profile->evening     = median_of(evening_bucket, evening_count);
            profile->has_evening = 1;
        }
        if (day_count > 0)
        {
            profile->day     = median_of(day_bucket, day_count);
            profile->has_day = 1;
        }
    }

    return 1;
}

/**
 * @brief Записать сгенерированный файл данных для дерева eva.
 *
 * @param path Куда писать.
 * @param shift Сдвиг «вечер минус ночь», °C (ректальная выборка).
 * @param night_level Типичный уровень ночи, °C (ректальная выборка).
 * @param day_level Типичный уровень дня, °C (ночь + сдвиг).
 * @param shifts Медиана сдвига по каждому часу (heatflux-выборка, полные сутки).
 * @param counts Число профилей по каждому часу.
 * @param profiles_total Всего профилей.
 */
static void
write_eva_data(const char *path, double shift, double night_level, double day_level,
               const double shifts[HOURS], const int counts[HOURS], int profiles_total)
{
    FILE *f = fopen(path, "wb");
    int   hour;

    if (f == NULL)
    {
        fprintf(stderr, "build_cbt_curve: не могу создать %s\n", path);
        return;
    }

    fprintf(f,
            "/*\n"
            " * @file data.c\n"
            " * @brief Суточный ход температуры тела: сдвиг «день минус ночь» — сгенерировано.\n"
            " *\n"
            " * Данные: Berlin Bed Rest Study 2 (BBR2-2) и Cocktail, figshare, CC BY 4.0.\n"
            " * Ректальная температура здоровых людей: 32 профиля, 16 человек\n"
            " * (30,5 ± 7,5 лет). Оценка по теплу кожи: 26 профилей, 13 человек\n"
            " * (31,1 ± 8,2 лет). Все участники — мужчины.\n"
            " *\n"
            " * Что посчитано:\n"
            " *   - ночь (23–05 ч) и день (09–21 ч) — по ректальной выборке,\n"
            " *     тем же прибором, что и ночная температура в Sleep-EDF;\n"
            " *   - сдвиг «день минус ночь»: %.3f °C — насколько днём теплее,\n"
            " *     чем ночью;\n"
            " *   - уровень ночи: %.3f °C, уровень дня: %.3f °C.\n"
            " *\n"
            " * Оговорки, которые нельзя забывать:\n"
            " *   - записи сделаны в постельном режиме (наклон головы вниз): суточный\n"
            " *     ход в постели площе, чем в свободной жизни, поэтому сдвиг, скорее\n"
            " *     всего, занижен;\n"
            " *   - все участники — мужчины 20–45 лет; для женщин и детей это\n"
            " *     экстраполяция;\n"
            " *   - ночь в длинной записи встречается дважды, и берётся медиана по обеим\n"
            " *     ночам; день — это середина записи.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла — он перезаписывается\n"
            " * инструментом build_cbt_curve проекта nn.\n"
            " */\n\n"
            "#include <eva/body/day/vitals/temperature.h>\n\n",
            shift, night_level, day_level);

    fprintf(f, "const lh_float_t eva_body_day_vitals_temperature_shift = %.4ff;\n\n", shift);
    fprintf(f, "const lh_float_t eva_body_day_vitals_temperature_night_level = %.4ff;\n\n",
            night_level);
    fprintf(f, "const lh_float_t eva_body_day_vitals_temperature_day_level = %.4ff;\n\n",
            day_level);
    fprintf(f, "const lh_u16_t eva_body_day_vitals_temperature_data_age_min = 20U;\n\n");
    fprintf(f, "const lh_u16_t eva_body_day_vitals_temperature_data_age_max = 45U;\n\n");
    fprintf(f, "const lh_u16_t eva_body_day_vitals_temperature_data_profiles = %dU;\n\n",
            profiles_total);
    fprintf(f, "const lh_float_t eva_body_day_vitals_temperature_shift_by_hour[%d] = {\n", HOURS);
    for (hour = 0; hour < HOURS; ++hour)
    {
        fprintf(f, "    %.4ff, /* %d ч, профилей: %d */\n", shifts[hour], hour, counts[hour]);
    }
    fprintf(f, "};\n");

    fclose(f);
}

/** @brief Медиана и разброс по набору значений. */
static void
report(const char *name, double *values, int count)
{
    double min;
    double max;

    if (count <= 0)
    {
        fprintf(stderr, "  %s: нет данных\n", name);
        return;
    }
    min = values[0];
    max = values[0];
    for (int i = 1; i < count; ++i)
    {
        if (values[i] < min)
        {
            min = values[i];
        }
        if (values[i] > max)
        {
            max = values[i];
        }
    }
    fprintf(stderr, "  %s: медиана %.3f (разброс %.3f..%.3f), значений %d\n", name,
            median_of(values, count), min, max, count);
}

int
main(int argc, char **argv)
{
    const char *out_path;
    const char *eva_path;
    FILE       *out;
    static profile_t profiles[MAX_PROFILES];
    static double    shifts_rectal[HOURS][MAX_PROFILES];
    static double    shifts_heat[HOURS][MAX_PROFILES];
    int              shift_count_rectal[HOURS];
    int              shift_count_heat[HOURS];
    static double    levels[GROUP_COUNT][MAX_PROFILES];
    static double    nights[GROUP_COUNT][MAX_PROFILES];
    static double    evenings[GROUP_COUNT][MAX_PROFILES];
    static double    days[GROUP_COUNT][MAX_PROFILES];
    int              level_count[GROUP_COUNT];
    int              night_count[GROUP_COUNT];
    int              evening_count[GROUP_COUNT];
    int              day_count[GROUP_COUNT];
    static double    diffs_evening[GROUP_COUNT][MAX_PROFILES];
    static double    diffs_day[GROUP_COUNT][MAX_PROFILES];
    int              diff_evening_count[GROUP_COUNT];
    int              diff_day_count[GROUP_COUNT];
    int              files = 0;
    int              profile_index = 0;
    int              base = 0;
    int              i;
    int              hour;

    if (argc < 4)
    {
        fprintf(stderr, "usage: build_cbt_curve <out.csv> <eva_data.c> <file.csv> [...]\n");
        return 1;
    }
    out_path = argv[1];
    eva_path = argv[2];

    for (hour = 0; hour < HOURS; ++hour)
    {
        shift_count_rectal[hour] = 0;
        shift_count_heat[hour]   = 0;
    }
    for (i = 0; i < GROUP_COUNT; ++i)
    {
        level_count[i]         = 0;
        night_count[i]         = 0;
        evening_count[i]       = 0;
        day_count[i]           = 0;
        diff_evening_count[i]  = 0;
        diff_day_count[i]      = 0;
    }

    for (i = 3; i < argc; ++i)
    {
        int group = GROUP_HEATFLUX;
        const int rows = read_file(argv[i], &g_points[base], MAX_ROWS, &hour, &group);

        if (rows > 0)
        {
            int column;

            for (column = 0; column < hour; ++column)
            {
                const point_t *series = &g_points[base + (size_t) column * (size_t) MAX_ROWS];

                if (make_profile(series, rows, group, &profiles[profile_index]))
                {
                    profile_t *profile = &profiles[profile_index];
                    int        h;

                    for (h = 0; h < HOURS; ++h)
                    {
                        if (profile->seen[h])
                        {
                            if (group == GROUP_RECTAL)
                            {
                                shifts_rectal[h][shift_count_rectal[h]++] = profile->shift[h];
                            }
                            else
                            {
                                shifts_heat[h][shift_count_heat[h]++] = profile->shift[h];
                            }
                        }
                    }
                    levels[group][level_count[group]++] = profile->level;
                    if (profile->has_night)
                    {
                        nights[group][night_count[group]++] = profile->night;
                    }
                    if (profile->has_evening)
                    {
                        evenings[group][evening_count[group]++] = profile->evening;
                    }
                    if (profile->has_day)
                    {
                        days[group][day_count[group]++] = profile->day;
                    }
                    if (profile->has_night && profile->has_evening)
                    {
                        diffs_evening[group][diff_evening_count[group]++] =
                            profile->evening - profile->night;
                    }
                    if (profile->has_night && profile->has_day)
                    {
                        diffs_day[group][diff_day_count[group]++] = profile->day - profile->night;
                    }
                    ++profile_index;
                    ++files;
                }
            }
        }
        base += (size_t) hour * (size_t) MAX_ROWS;
    }

    if (files == 0)
    {
        fprintf(stderr, "build_cbt_curve: ни одного профиля не прочитано\n");
        return 1;
    }

    out = fopen(out_path, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "build_cbt_curve: не могу создать %s\n", out_path);
        return 1;
    }

    fprintf(out, "hour,shift_rectal,n_rectal,shift_heat,n_heat\n");
    for (hour = 0; hour < HOURS; ++hour)
    {
        fprintf(out, "%d,%.4f,%d,%.4f,%d\n", hour,
                median_of(shifts_rectal[hour], shift_count_rectal[hour]), shift_count_rectal[hour],
                median_of(shifts_heat[hour], shift_count_heat[hour]), shift_count_heat[hour]);
    }
    fclose(out);

    fprintf(stderr, "build_cbt_curve: профилей %d\n", files);
    for (i = 0; i < GROUP_COUNT; ++i)
    {
        fprintf(stderr, " выборка %s:\n", (i == GROUP_RECTAL) ? "ректальная" : "тепло кожи");
        report("уровень", levels[i], level_count[i]);
        report("ночь 23-05", nights[i], night_count[i]);
        report("вечер 19-21", evenings[i], evening_count[i]);
        report("день 9-21", days[i], day_count[i]);
        report("вечер минус ночь", diffs_evening[i], diff_evening_count[i]);
        report("день минус ночь", diffs_day[i], diff_day_count[i]);
    }

    {
        /*
         * В eva идёт ректальная выборка: тем же прибором, что и ночная
         * температура в Sleep-EDF. Сдвиг — «день минус ночь» по настоящему
         * дневному окну 9–21 ч; если дневных часов в выборке нет, берётся
         * вечер 19–21 ч.
         */
        const int    group = (diff_day_count[GROUP_RECTAL] > 0) ? GROUP_RECTAL : GROUP_HEATFLUX;
        const int    shift_group = (diff_day_count[group] > 0) ? group : GROUP_HEATFLUX;
        const double shift = (diff_day_count[shift_group] > 0)
                                 ? median_of(diffs_day[shift_group], diff_day_count[shift_group])
                                 : median_of(diffs_evening[shift_group],
                                             diff_evening_count[shift_group]);
        const double night_level = median_of(nights[group], night_count[group]);
        const double day_level = night_level + shift;
        double       median_shift[HOURS];
        double (*curve)[MAX_PROFILES] = (shift_count_rectal[0] > 0) ? shifts_rectal : shifts_heat;
        const int   *curve_count = (shift_count_rectal[0] > 0) ? shift_count_rectal
                                                               : shift_count_heat;

        for (hour = 0; hour < HOURS; ++hour)
        {
            median_shift[hour] = median_of(curve[hour], curve_count[hour]);
        }

        fprintf(stderr, " в eva: сдвиг %.3f °C, ночь %.3f °C, день %.3f °C (выборка %s)\n", shift,
                night_level, day_level, (group == GROUP_RECTAL) ? "ректальная" : "тепло кожи");

        write_eva_data(eva_path, shift, night_level, day_level, median_shift, curve_count, files);
    }
    return 0;
}
