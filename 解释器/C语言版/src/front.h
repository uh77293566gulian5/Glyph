#ifndef GLYPH_FRONT_H
#define GLYPH_FRONT_H

#include "glyph.h"

/* Glyph Front: the small procedural UI language.  It has its own lexer,
 * parser and evaluator; it does not call the Glyph array-language engine. */

typedef struct FNode FrontTreeNode;

typedef struct FrontResult {
    char *tree;                 /* rendered indented node tree, or NULL on error */
    size_t nodes;               /* number of nodes in the result tree */
    FrontTreeNode *root;        /* neutral node tree while this result lives */
    void *arena;                /* retained allocation arena for root */
    GlyphError error;           /* error.msg == NULL on success */
} FrontResult;

FrontResult front_run_source(const char *source);
void front_result_free(FrontResult *result);

/* Read-only access to the neutral node tree used by the terminal and native
 * renderers.  Pointers stay valid until front_result_free(). */
const FrontTreeNode *front_tree_root(const FrontResult *result);
const char *front_tree_kind(const FrontTreeNode *node, size_t *len);
const char *front_tree_text(const FrontTreeNode *node, size_t *len);
size_t front_tree_child_count(const FrontTreeNode *node);
const FrontTreeNode *front_tree_child(const FrontTreeNode *node, size_t index);
size_t front_tree_attr_count(const FrontTreeNode *node);
const char *front_tree_attr_name(const FrontTreeNode *node, size_t index, size_t *len);
const char *front_tree_attr_value(const FrontTreeNode *node, size_t index, size_t *len);
const char *front_tree_attr(const FrontTreeNode *node, const char *name);

#endif
