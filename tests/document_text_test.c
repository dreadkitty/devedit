#include <glib.h>

#include "document_text.h"

static guint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("[FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static void check_transform(const gchar *input, gboolean trim,
                            gboolean newline, const gchar *expected,
                            const gchar *message)
{
    g_autofree gchar *actual =
        dev_document_transform_text(input, trim, newline);
    if (g_strcmp0(actual, expected) != 0) {
        g_printerr("[FAIL] %s: expected [%s], got [%s]\n",
                   message, expected, actual);
        failures++;
    }
}

static void test_transform(void)
{
    check_transform("one  \n  two\t\n\n", TRUE, FALSE,
                    "one\n  two\n\n", "trim trailing spaces and tabs");
    check_transform("hello", FALSE, TRUE,
                    "hello\n", "add missing final newline");
    check_transform("hello\n", FALSE, TRUE,
                    "hello\n", "do not duplicate final newline");
    check_transform("  hello \t", FALSE, FALSE,
                    "  hello \t", "preserve text when transforms are disabled");
    check_transform("", TRUE, TRUE, "", "leave empty document empty");
}

static void test_count(void)
{
    gsize words = 99, chars = 99;
    dev_document_count("café 世界\n", &words, &chars);
    CHECK(words == 2, "Unicode text counts two words");
    CHECK(chars == 8, "character count uses Unicode code points");

    dev_document_count("one\342\200\203two", &words, &chars);
    CHECK(words == 2, "Unicode whitespace separates words");
    CHECK(chars == 7, "Unicode whitespace counts as one character");

    dev_document_count("", &words, &chars);
    CHECK(words == 0 && chars == 0, "empty text has zero words and characters");

    words = 99;
    dev_document_count("one two", &words, NULL);
    CHECK(words == 2, "word count supports a NULL character output");

    chars = 99;
    dev_document_count("one two", NULL, &chars);
    CHECK(chars == 7, "character count supports a NULL word output");
}

int main(void)
{
    test_transform();
    test_count();
    if (failures == 0) g_print("document-text: all tests passed\n");
    return failures == 0 ? 0 : 1;
}
