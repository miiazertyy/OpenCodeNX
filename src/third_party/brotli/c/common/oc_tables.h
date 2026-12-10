/* OpenCodeNX: Brotli's static tables, unpacked at first use (oc_tables.c). */

#ifndef BROTLI_COMMON_OC_TABLES_H_
#define BROTLI_COMMON_OC_TABLES_H_

#include "dictionary.h"

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

/* Fills dict->data, kStaticDictionaryHashWords and kStaticDictionaryHashLengths
   (enc/dictionary_hash.h), kStaticDictionaryBuckets and kStaticDictionaryWords
   (enc/static_dict_lut.h), once; safe to call from several threads. */
void OcBrotliInitTables(BrotliDictionary* dict);

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif

#endif  /* BROTLI_COMMON_OC_TABLES_H_ */
