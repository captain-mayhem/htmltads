#ifndef DOCSEARCH_H
#define DOCSEARCH_H

/*
 *   Doc Search: a full-text search over the locally installed documentation,
 *   for the Workbench's documentation search window.
 *
 *   The first search builds an index of the documentation files and stores
 *   it in the index file; later searches load it from there, and rebuild it
 *   when the documentation files change.  On Windows, as in the original
 *   docsearch.dll, a search without an index file first asks whether to
 *   build it (no results if the user declines), a window shows the build's
 *   progress, and a failed build is reported in a message box.
 *
 *   Query syntax: words separated by spaces; a result must contain all of
 *   them.  A word also finds its simple English variants (plural, -ed, -ing
 *   forms).  "quoted words" must appear as a phrase, without variants.  A
 *   word ending in '*' matches every word starting with it.  A word starting
 *   with '-' excludes the documents containing it.  Case is ignored.
 */

#include <docsearch_export.h>

/* returns nonzero: local documentation search is available */
DOCSEARCH_EXPORT int docsearch_available();

/* the result list of a search (opaque) */
struct docsearch_result_list_t;
typedef struct docsearch_result_list_t* docsearch_result_list;

/*
 *   Details of one result.  The strings belong to the result list and stay
 *   valid until docsearch_free_list().  'fname' is the file's full path,
 *   'title' its title (empty if it has none), and 'summary' an HTML excerpt
 *   of the text around the match, with the matching words in bold.
 */
struct docsearch_details {
    const char* fname;
    const char* title;
    const char* summary;
};

/*
 *   Run a search.  'flags' is reserved (pass 0).  'indexfile' is where the
 *   index is stored.  'dir' is the root directory the documentation
 *   directories 'doc_dirs' (doc_dir_cnt entries) are relative to.  Returns
 *   the result list, best matches first, and its length in '*count'; returns
 *   null (with '*count' zero) when the query can't be run.
 */
DOCSEARCH_EXPORT docsearch_result_list docsearch_execute(int flags, const char* query, int* count,
    const char* indexfile, const char* dir, const char* doc_dirs[], int doc_dir_cnt);

/* get the details of result 'i' (from 0); returns nonzero on success */
DOCSEARCH_EXPORT int docsearch_get_details(docsearch_result_list lst, int i, docsearch_details* d);

/* free a result list (null is allowed) */
DOCSEARCH_EXPORT void docsearch_free_list(docsearch_result_list lst);

#endif
