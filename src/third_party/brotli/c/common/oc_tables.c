/* OpenCodeNX: Brotli's static dictionary (RFC 7932) and the encoder's tables
   on it, made at first use instead of kept in the binary as they are (about
   400 KB). The dictionary and the encoder's hash table are inflated from
   ../../oc_pack.py's deflated copy; the encoder's lookup table (buckets of
   words by the hash of their first four bytes) is built from the
   dictionary, by the rule of BuildDictionaryLut() in enc/encoder_dict.c.
   oc_pack.py checks that rule against Brotli's own table. */

#include <pthread.h>
#include <string.h>
#include <zlib.h>

#include "dictionary.h"
#include "oc_tables.h"
#include "platform.h"
#include "transform.h"
#include "../enc/dictionary_hash.h"
#include "../enc/static_dict_lut.h"
#include "oc_tables_data.h"

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

#define OC_DICTIONARY_SIZE 122784
#define OC_NUM_HASH 32768
#define OC_NUM_WORDS 31705
#define OC_SKIP_BYTES ((OC_BROTLI_CANDIDATES + 7) / 8)

BROTLI_INTERNAL uint16_t kStaticDictionaryHashWords[OC_NUM_HASH];
BROTLI_INTERNAL uint8_t kStaticDictionaryHashLengths[OC_NUM_HASH];
BROTLI_INTERNAL uint16_t kStaticDictionaryBuckets[OC_NUM_HASH];
BROTLI_INTERNAL DictWord kStaticDictionaryWords[OC_NUM_WORDS];

static uint8_t oc_dictionary[OC_DICTIONARY_SIZE];
static uint8_t oc_skip[OC_SKIP_BYTES];
static pthread_mutex_t oc_lock = PTHREAD_MUTEX_INITIALIZER;
static int oc_done = 0;

/* Inflates kOcBrotliPacked into the tables; 0 if zlib could not. */
static int OcUnpack(void) {
  z_stream z;
  int ok = 1;
  size_t i;
  struct { void* p; size_t n; } part[4];
  part[0].p = oc_dictionary;
  part[0].n = sizeof(oc_dictionary);
  part[1].p = kStaticDictionaryHashWords;
  part[1].n = sizeof(kStaticDictionaryHashWords);
  part[2].p = kStaticDictionaryHashLengths;
  part[2].n = sizeof(kStaticDictionaryHashLengths);
  part[3].p = oc_skip;
  part[3].n = sizeof(oc_skip);
  memset(&z, 0, sizeof(z));
  if (inflateInit(&z) != Z_OK) return 0;
  z.next_in = (Bytef*)kOcBrotliPacked;
  z.avail_in = (uInt)sizeof(kOcBrotliPacked);
  for (i = 0; i < 4 && ok; ++i) {
    int r;
    z.next_out = (Bytef*)part[i].p;
    z.avail_out = (uInt)part[i].n;
    r = inflate(&z, Z_SYNC_FLUSH);
    ok = z.avail_out == 0 && (r == Z_OK || (i == 3 && r == Z_STREAM_END));
  }
  inflateEnd(&z);
  /* the hash words are little-endian */
  for (i = 0; i < OC_NUM_HASH; ++i) {
    const uint8_t* b = (const uint8_t*)&kStaticDictionaryHashWords[i];
    kStaticDictionaryHashWords[i] = (uint16_t)(b[0] | (b[1] << 8));
  }
  return ok;
}

static uint32_t OcHash(const uint8_t* w) {
  uint32_t v = (uint32_t)w[0] | ((uint32_t)w[1] << 8) |
      ((uint32_t)w[2] << 16) | ((uint32_t)w[3] << 24);
  return (v * kDictHashMul32) >> (32 - kDictNumBits);
}

/* The lookup table's words, in BuildDictionaryLut()'s order: each word of
   the dictionary, then each word with its first letter in upper case (if
   its first byte is ASCII) and with all its letters in upper case (if it is
   all ASCII), less those oc_skip marks. Counts the words of each bucket
   (place = 0), or puts each word at its bucket's next place (place = 1). */
static void OcWords(const BrotliDictionary* d, int place) {
  uint16_t* buckets = kStaticDictionaryBuckets;
  uint32_t cand = 0;
  int pass, len, idx, k, j;
  for (pass = 0; pass < 2; ++pass) {
    for (len = 4; len <= 24; ++len) {
      int n = d->size_bits_by_length[len] ? 1 << d->size_bits_by_length[len] : 0;
      for (idx = 0; idx < n; ++idx) {
        const uint8_t* w = &d->data[d->offsets_by_length[len] + (size_t)len * idx];
        /* k: 0 the word, 1 first letter upper, 2 all letters upper */
        for (k = pass; k < (pass ? 3 : 1); ++k) {
          uint8_t up[4];
          DictWord e;
          uint32_t key;
          if (k == 1 && w[0] >= 128) continue;
          if (k == 2) {
            for (j = 0; j < len && w[j] < 128; ++j) {}
            if (j < len) continue;
          }
          if (k) {
            uint32_t c = cand++;
            if (oc_skip[c >> 3] & (1u << (c & 7))) continue;
          }
          memcpy(up, w, 4);
          for (j = 0; j < (k == 2 ? 4 : k); ++j) {
            if (up[j] >= 'a' && up[j] <= 'z') up[j] ^= 32;
          }
          e.len = (uint8_t)len;
          e.transform = (uint8_t)(k == 0 ? 0 : k == 1 ?
              BROTLI_TRANSFORM_UPPERCASE_FIRST : BROTLI_TRANSFORM_UPPERCASE_ALL);
          e.idx = (uint16_t)idx;
          key = OcHash(up);
          if (place) {
            kStaticDictionaryWords[buckets[key]++] = e;
          } else {
            ++buckets[key];
          }
        }
      }
    }
  }
}

/* kStaticDictionaryBuckets and kStaticDictionaryWords: each bucket holds the
   place of its first word (0: none); the last word of a bucket is marked
   (len | 0x80). Word 0 is unused. */
static int OcBuildLut(const BrotliDictionary* d) {
  uint16_t* buckets = kStaticDictionaryBuckets;
  uint32_t i, next = 1;
  memset(buckets, 0, sizeof(kStaticDictionaryBuckets));
  OcWords(d, 0);
  for (i = 0; i < OC_NUM_HASH; ++i) {
    if (buckets[i]) {
      uint32_t count = buckets[i];
      buckets[i] = (uint16_t)next;
      next += count;
      if (next > OC_NUM_WORDS) return 0;
    }
  }
  if (next != OC_NUM_WORDS) return 0;
  OcWords(d, 1);
  /* each bucket now holds its end */
  memset(&kStaticDictionaryWords[0], 0, sizeof(kStaticDictionaryWords[0]));
  next = 1;
  for (i = 0; i < OC_NUM_HASH; ++i) {
    if (buckets[i]) {
      uint32_t end = buckets[i];
      kStaticDictionaryWords[end - 1].len |= 0x80;
      buckets[i] = (uint16_t)next;
      next = end;
    }
  }
  return 1;
}

void OcBrotliInitTables(BrotliDictionary* dict) {
  pthread_mutex_lock(&oc_lock);
  if (!oc_done) {
    /* The dictionary stays zeros if zlib had no memory for its window. */
    int ok = OcUnpack();
    BrotliSetDictionaryData(oc_dictionary);
    oc_done = ok && OcBuildLut(dict);
  }
  pthread_mutex_unlock(&oc_lock);
}

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
