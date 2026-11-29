#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "csilk/util/csv.h"

static void
test_csv_escape_edges(void)
{
    char buf[64];

    assert(csilk_csv_escape(NULL, sizeof(buf), "abc") == -1);
    assert(csilk_csv_escape(buf, 0, "abc") == -1);

    /* Carriage return requires quoting */
    assert(csilk_csv_escape(buf, sizeof(buf), "a\rb") > 0);
    assert(strcmp(buf, "\"a\rb\"") == 0);

    /* Small buffer truncation with quote escaping */
    char tiny3[3] = {0};
    assert(csilk_csv_escape(tiny3, sizeof(tiny3), "a,b") >= 0);
    assert(tiny3[2] == '\0');

    char tiny5[5] = {0};
    assert(csilk_csv_escape(tiny5, sizeof(tiny5), "\"\"") >= 0);
    assert(tiny5[4] == '\0');
}

static void
test_csv_parse_field_edges(void)
{
    char   out[8];
    size_t consumed = 0;

    assert(csilk_csv_parse_field(NULL, 3, out, sizeof(out), &consumed) == -1);
    assert(csilk_csv_parse_field("abc", 3, NULL, sizeof(out), &consumed) == -1);
    assert(csilk_csv_parse_field("abc", 3, out, 0, &consumed) == -1);

    /* Unquoted truncation and NULL chars_consumed */
    assert(csilk_csv_parse_field("abcdefghijkl,x", 14, out, sizeof(out), NULL) == 0);
    assert(strcmp(out, "abcdefg") == 0);

    /* Unclosed quote + doubled quote truncation */
    assert(csilk_csv_parse_field("\"12345678\"\"9", 12, out, sizeof(out), &consumed) == 0);
    assert(strcmp(out, "1234567") == 0);
    assert(consumed == 12);
}

static void
test_csv_parse_row_ext_cases(void)
{
    char  f0[16], f1[16], f2[16];
    char* fields[3] = {f0, f1, f2};
    int   count = 0;

    assert(csilk_csv_parse_row_ext(NULL, 3, fields, 16, 3, &count) == -1);
    assert(csilk_csv_parse_row_ext("a,b", 3, NULL, 16, 3, &count) == -1);
    assert(csilk_csv_parse_row_ext("a,b", 3, fields, 16, 3, NULL) == -1);
    assert(csilk_csv_parse_row_ext("a,b", 3, fields, 16, 0, &count) == -1);

    char out_legacy[12][512];
    assert(csilk_csv_parse_row(NULL, 1, out_legacy, &count) == -1);
    assert(csilk_csv_parse_row("a", 1, NULL, &count) == -1);
    assert(csilk_csv_parse_row("a", 1, out_legacy, NULL) == -1);

    /* LF line ending and max_fields cap */
    const char* row1 = "one,two,three,four\n";
    assert(csilk_csv_parse_row_ext(row1, strlen(row1), fields, 16, 3, &count) == 3);
    assert(count == 3);
    assert(strcmp(f0, "one") == 0);
    assert(strcmp(f1, "two") == 0);
    assert(strcmp(f2, "three") == 0);

    /* Empty fields and EOF without newline */
    const char* row2 = ",mid,";
    assert(csilk_csv_parse_row_ext(row2, strlen(row2), fields, 16, 3, &count) == 2);
    assert(count == 2);
    assert(strcmp(f0, "") == 0);
    assert(strcmp(f1, "mid") == 0);
}

int
main(void)
{
    test_csv_escape_edges();
    test_csv_parse_field_edges();
    test_csv_parse_row_ext_cases();
    printf("test_csv_ext: ALL PASSED\n");
    return 0;
}
