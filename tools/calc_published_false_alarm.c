/* calc_published_false_alarm.c - сколько здоровых помечала бы предварительная
 * граница насыщения.
 *
 * usage: calc_published_false_alarm <reference.csv>
 *
 * Смысл: предварительная норма (клинические справочники) даёт нижнюю границу
 * насыщения 95 % для всех возрастов. Для людей 65+ это ошибка: их здоровое
 * дневное насыщение ниже 95 %, и такая граница помечает здоровых как гипоксичных.
 * Сколько именно - считаем здесь, из опубликованной модели Shapiro 2023.
 *
 * Константы модели берём из эталонной таблицы (data/published/published_reference.csv),
 * а не из исходников: это тот же файл, из которого emit_eva_published_norms
 * делает границы слоя. Один источник правды.
 *
 * Модель (строки kind = model, source = shapiro2023):
 *   низковысотные: SpO2 = 97.65 - 0.0322 * возраст, SEE 1.14
 *   полная когорта: SpO2 = 96.66 - 0.0314 * возраст, SEE 1.12
 * В таблице лежит низковысотная: она того же типа измерение (пульсоксиметрия),
 * что и наш собственный пул взрослых, и она сходится с ним.
 *
 * Доля здоровых ниже границы: P(SpO2 < 95) = Phi((95 - среднее) / SEE),
 * где Phi - функция нормального распределения.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Предварительная нижняя граница насыщения из клинических справочников. */
#define PRELIMINARY_LOWER 95.0

/** @brief Младший возраст, для которого смотрим. */
#define AGE_MIN 65

/** @brief Старший возраст, для которого смотрим. */
#define AGE_MAX 101

/** @brief Максимум строк в эталонной таблице. */
#define MAX_ROWS 64

/** @brief Длина строки таблицы. */
#define LINE_MAX 512

/**
 * @brief Опубликованная регрессия среднего насыщения по возрасту.
 */
typedef struct
{
    double constant; /**< Среднее в возрасте 0. */
    double slope;    /**< Наклон по возрасту, в процентах за год. */
    double see;      /**< Разброс около среднего, в процентах. */
    int found;       /**< Модель найдена в таблице: 1 - да. */
} model_t;

/**
 * @brief Нормальная функция распределения.
 *
 * @param z Аргумент.
 * @return Значение функции в точке z.
 */
double phi(double z)
{
    return 0.5 * (1.0 + erf(z / sqrt(2.0)));
}

/**
 * @brief Взять поле строки CSV по номеру.
 *
 * @param line Строка таблицы.
 * @param index Номер поля, с нуля.
 * @param out Поле, без запятых и хвостовых пробелов.
 * @param size Размер буфера.
 * @return 1 - поле найдено, 0 - нет.
 */
int csv_field(const char *line, int index, char *out, size_t size)
{
    const char *cursor = line;
    int current = 0;
    size_t length = 0;

    while (current < index)
    {
        const char *comma = strchr(cursor, ',');

        if (comma == NULL)
        {
            return 0;
        }

        cursor = comma + 1;
        current += 1;
    }

    while (*cursor != '\0' && *cursor != ',' && *cursor != '\n' && *cursor != '\r')
    {
        if (length + 1U < size)
        {
            out[length] = *cursor;
            length += 1U;
        }

        cursor += 1;
    }

    out[length] = '\0';

    while (length > 0U && (out[length - 1U] == ' ' || out[length - 1U] == '\t'))
    {
        out[length - 1U] = '\0';
        length -= 1U;
    }

    return 1;
}

/**
 * @brief Прочитать модель из эталонной таблицы.
 *
 * @param path Путь к таблице.
 * @param model Модель, которую надо заполнить.
 * @return 0 - модель найдена, 1 - нет.
 */
int read_model(const char *path, model_t *model)
{
    FILE *file = fopen(path, "r");
    char line[LINE_MAX];
    int header = 1;

    if (file == NULL)
    {
        fprintf(stderr, "calc_published_false_alarm: не открылся %s\n", path);
        return 1;
    }

    while (fgets(line, (int)sizeof(line), file) != NULL)
    {
        char source[128];
        char indicator[32];
        char kind[32];
        char constant[64];
        char slope[64];
        char see[64];

        if (header == 1)
        {
            header = 0;
            continue;
        }

        if (csv_field(line, 0, source, sizeof(source)) == 0
            || csv_field(line, 1, indicator, sizeof(indicator)) == 0
            || csv_field(line, 4, kind, sizeof(kind)) == 0)
        {
            continue;
        }

        if (strcmp(kind, "model") != 0 || strcmp(indicator, "spo2") != 0
            || strcmp(source, "shapiro2023") != 0)
        {
            continue;
        }

        if (csv_field(line, 7, constant, sizeof(constant)) == 0
            || csv_field(line, 8, slope, sizeof(slope)) == 0
            || csv_field(line, 9, see, sizeof(see)) == 0)
        {
            continue;
        }

        model->constant = atof(constant);
        model->slope = atof(slope);
        model->see = atof(see);
        model->found = 1;
        break;
    }

    fclose(file);

    if (model->found == 0)
    {
        fprintf(stderr, "calc_published_false_alarm: в таблице нет модели shapiro2023\n");
    }

    return model->found == 0;
}

/**
 * @brief Точка файла.
 *
 * @param file Файл.
 * @param age Возраст.
 * @param model Модель.
 * @return Доля здоровых ниже предварительной границы.
 */
double share_below(FILE *file, int age, const model_t *model)
{
    const double mean = model->constant + model->slope * (double)age;
    const double z = (PRELIMINARY_LOWER - mean) / model->see;

    fprintf(file, "%4d | %8.3f | %8.4f | %6.2f %%\n", age, mean, phi(z), 100.0 * phi(z));

    return phi(z);
}

int main(int argc, char **argv)
{
    model_t model = {0.0, 0.0, 0.0, 0};
    int age;

    if (argc < 2)
    {
        fprintf(stderr, "usage: calc_published_false_alarm <reference.csv>\n");
        return 1;
    }

    if (read_model(argv[1], &model) != 0)
    {
        return 1;
    }

    printf("модель Shapiro 2023 (низковысотные): %.2f %+.4f * возраст, SEE %.2f\n",
           model.constant, model.slope, model.see);
    printf("предварительная граница: %.1f %%\n", PRELIMINARY_LOWER);
    printf("возраст | среднее | доля ниже | %% здоровых помечены как гипоксичные\n");

    for (age = AGE_MIN; age <= AGE_MAX; age += 1)
    {
        share_below(stdout, age, &model);
    }

    return 0;
}
