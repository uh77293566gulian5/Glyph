/* Embedded copies of the five demo programs for the app, REPL and browser. */
#ifndef GLYPH_EXAMPLES_EMBEDDED_H
#define GLYPH_EXAMPLES_EMBEDDED_H

typedef struct GlyphEmbeddedExample {
    const char *name;
    const char *source;
} GlyphEmbeddedExample;

#define GLYPH_EXAMPLE_COUNT 5
#define GLYPH_EXAMPLES_INITIALIZER { \
    {"인사", "# hello.gph — 오른쪽에서 왼쪽 계산과 문자열.\n보여 \"안녕, 글리프\"\n보여 2 * 3 + 4\n보여 (2 * 3) + 4\n보여 수열 5\n보여 [1 2 3] + 10\n"}, \
    {"벡터", "# vectors.gph — 브로드캐스트, 비교, 축약, 스캔.\n수들 <- 수열 6\n보여 수들\n보여 수들 + 10\n보여 수들 * 수들\n보여 수들 < 3\n보여 +/ 수들\n보여 */ [1 2 3 4]\n보여 +\\ [1 2 3 4 5]\n보여 최대/ [3 9 2 7]\n보여 최소/ [3 9 2 7]\n보여 역순 수들\n보여 모양 수들\n"}, \
    {"재귀", "# recursion.gph — 단일 표현식 함수, 배열 전체에 스며듦.\n피보 <- {\n  만약 x < 2 그러면 x 아니면 (피보 (x - 1)) + (피보 (x - 2))\n}\n계승 <- {\n  만약 x = 0 그러면 1 아니면 x * 계승 (x - 1)\n}\n보여 피보 수열 10\n보여 계승 6\n보여 피보 15\n"}, \
    {"행렬", "# matrix.gph — 중첩 배열, 모양, 행, 다중 색인.\n행렬 <- [[1 2 3] [4 5 6]]\n보여 행렬\n보여 모양 행렬\n보여 길이 행렬\n보여 +/ 행렬\n보여 행렬 @ 1\n보여 행렬 @ (1 2)\n보여 역순 행렬\n"}, \
    {"접기", "# folds.gph — 함수 값과 구조 조합.\n제곱 <- { x * x }\n보여 제곱 7\n보여 제곱 수열 5\n보여 1 , 2 , 3\n보여 [1 2] , [3 4] , [5 6]\n보여 (수열 4) * (수열 4)\n보여 모양 [[1 2] [3 4]]\n"} \
}

#endif
