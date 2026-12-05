/*
 * tkWordDict.c --
 *
 *      This file implements dictionaries to be used when segmenting text in
 *      languages which are written without spaces between words, such as Thai,
 *      Lao and Khmer.  While called "dictionaries" in the Uncode community
 *      these data structures would be called "sets" in most programming
 *      languages.
 *      
 *      The implementation uses a Tcl hash table.  Since the table is being
 *      used as a set, the hash values are all 0.  The main public interface
 *      function, TkWordDictContains, simply answers the question of whether a
 *      given string is in the "dictionary".
 *
 *      While the keys are UTF-8 encoded strings, the dictionary is used in a
 *      context where it is necessary to decide whether a substring of a larger
 *      string is in the dictionary.  Since a substring is not null-terminated,
 *      the key used by the WordDict hash table is actually a two-element
 *      struct containing a char pointer and a length.
 *
 *      Each entry in the hash table holds an offset to a string in a string
 *      pool stored in a contiguous byte array.  The data used to populate the
 *      hash table are stored in a .dict file as '\n'-terminated strings.  So,
 *      for simplicity, the strings in the string pool are also
 *      '\n'-terminated.
 *
 *      The hash entries are also allocated in a single contiguous block.
 *      Having contiguous hash entries and contiguous data strings is meant to
 *      increase the likelihood that all relevant data will be in level 1 or
 *      level 2 cache when the hash table is in use.
 *
 * Copyright (c) 2026 Marc Culler.
 *
 * See the file "license.terms" for information on usage and redistribution.
 */


#include "tkInt.h"
#ifdef _MSC_VER
#   include <intrin.h>
#endif

typedef struct {
    const char *str;
    size_t len;
} WordDictKey;

typedef struct {
    Tcl_HashTable table;
    char *stringPool;           /* NULL until first lookup */
    Tcl_HashEntry *entries;     /* Contiguous array for all entries */
    size_t numEntries;
    size_t maxBytes;            /* Longest word in UTF-8 bytes */
    int initialized;
} WordDict;

#define GET_WORD_DICT(tablePtr) \
    ((WordDict *)((char *)(tablePtr) - offsetof(WordDict, table)))

/*
 * This array of filenames must match the order and length of the public
 * TkWordDictLanguage enum defined in tkInt.h, to allow using the enum value as
 * an index into this list.
 */

static const char *const dictFileNames[TK_WORD_DICT_LANGUAGE_COUNT] = {
    "thai.dict",
    "lao.dict",
    "khmer.dict",
    "myanmar.dict",
};

TCL_DECLARE_MUTEX(wordDictMutex);

static WordDict wordDicts[TK_WORD_DICT_LANGUAGE_COUNT];
static int exitHandlerRegistered = 0;
static char *wordDictLibraryDir = NULL;

/* Forward declarations for wordDictKeyType callbacks */
static TCL_HASH_TYPE    wordDictHashKey(Tcl_HashTable *tablePtr, void *keyPtr);
static int              wordDictCompareKeys(void *keyPtr, Tcl_HashEntry *hPtr);
static Tcl_HashEntry *  wordDictAllocEntry(Tcl_HashTable *tablePtr, void *keyPtr);
static void             wordDictFreeEntry(Tcl_HashEntry *hPtr);

static const Tcl_HashKeyType wordDictKeyType = {
    TCL_HASH_KEY_TYPE_VERSION,  /* version */
    0,                          /* flags */
    wordDictHashKey,            /* hashKeyProc */
    wordDictCompareKeys,        /* compareKeysProc */
    wordDictAllocEntry,         /* allocEntryProc */
    wordDictFreeEntry           /* freeEntryProc */
};


/*
 *---------------------------------------------------------------------------
 * wordDictHashKey --
 *
 *      Copies Tcl's string hashing algorithm to hash a WordDictKey.
 *
 *---------------------------------------------------------------------------
 */
static TCL_HASH_TYPE
wordDictHashKey(
    Tcl_HashTable *tablePtr,
    void *keyPtr)
{
    const WordDictKey *key = (const WordDictKey *)keyPtr;
    const char *str = key->str;
    TCL_HASH_TYPE result = 0;

    (void)tablePtr;
    for (size_t i = 0; i < key->len; i++) {
        result += (result << 3) + (unsigned char)str[i];
    }
    return result;
}

/*
 *---------------------------------------------------------------------------
 * wordDictCompareKeys --
 *
 *      Compares a key to the '\n'-terminated string stored at
 *      the entry's offset in stringPool.
 *---------------------------------------------------------------------------
 */
static int
wordDictCompareKeys(
    void *keyPtr,
    Tcl_HashEntry *hPtr)
{
    const WordDictKey *k = (const WordDictKey *)keyPtr;
    WordDict *dict = GET_WORD_DICT(hPtr->tablePtr);
    const char *str2 = dict->stringPool
            + (size_t)PTR2INT(hPtr->key.oneWordValue);

    return strncmp(k->str, str2, k->len) == 0 && str2[k->len] == '\n';
}

/*
 *---------------------------------------------------------------------------
 * wordDictAllocEntry --
 *
 *      Returns the next Tcl_HashEntry slot from the pre-allocated entry array
 *      and stores the string's byte offset in oneWordValue.
 *---------------------------------------------------------------------------
 */
static Tcl_HashEntry *
wordDictAllocEntry(
    Tcl_HashTable *tablePtr,
    void *keyPtr)
{
    const WordDictKey *q = (const WordDictKey *)keyPtr;
    WordDict *dict = GET_WORD_DICT(tablePtr);
    Tcl_HashEntry *hPtr = &dict->entries[dict->numEntries++];
    size_t offset = (size_t)(q->str - dict->stringPool);
    hPtr->key.oneWordValue = INT2PTR(offset);
    return hPtr;
}

/*
 *---------------------------------------------------------------------------
 * wordDictFreeEntry --
 *
 *      No-op callback for Tcl_DeleteHashTable; entries are freed together as
 *      a single contiguous array in wordDictExitProc.
 *---------------------------------------------------------------------------
 */
static void
wordDictFreeEntry(
    Tcl_HashEntry *hPtr)
{
    (void)hPtr;
}

/*
 *---------------------------------------------------------------------------
 * wordDictExitProc --
 *
 *      Releases all initialized dictionary resources during process
 *      finalization.
 *---------------------------------------------------------------------------
 */
static void
wordDictExitProc(
    void *clientData)
{
    (void)clientData;

    Tcl_MutexLock(&wordDictMutex);
    for (int i = 0; i < TK_WORD_DICT_LANGUAGE_COUNT; i++) {
        WordDict *dict = &wordDicts[i];
        if (dict->initialized) {
            Tcl_DeleteHashTable(&dict->table);
            if (dict->entries != NULL) {
                Tcl_Free(dict->entries);
            }
            if (dict->stringPool != NULL) {
                Tcl_Free(dict->stringPool);
            }
        }
    }
    memset(wordDicts, 0, sizeof(wordDicts));
    exitHandlerRegistered = 0;
    Tcl_MutexUnlock(&wordDictMutex);
    if (wordDictLibraryDir) {
	Tcl_Free(wordDictLibraryDir);
	wordDictLibraryDir = NULL;
    }
}

/*
 *---------------------------------------------------------------------------
 * initWordDict --
 *
 *      Constructs the path of the dictionary file, reads it into memory,
 *      records the longest word length in bytes, and populates the hash table
 *      for language. The caller should hold wordDictMutex.
 *---------------------------------------------------------------------------
 */
static void
initializeWordDict(
    TkWordDictLanguage language)
{
    WordDict *dict = &wordDicts[language];
    memset(&wordDicts[language], 0, sizeof(WordDict));
    Tcl_InitCustomHashTable(&dict->table, TCL_CUSTOM_TYPE_KEYS,
            &wordDictKeyType);
    Tcl_Obj *libObj = Tcl_NewStringObj(wordDictLibraryDir, -1);
    Tcl_IncrRefCount(libObj);
    Tcl_Obj *fileObj = Tcl_NewStringObj(dictFileNames[language], -1);
    Tcl_IncrRefCount(fileObj);
    Tcl_Obj *pathObj = Tcl_FSJoinToPath(libObj, 1, &fileObj);
    Tcl_IncrRefCount(pathObj);
    Tcl_DecrRefCount(fileObj);
    Tcl_DecrRefCount(libObj);
    Tcl_Channel chan = Tcl_FSOpenFileChannel(NULL, pathObj, "rb", 0);
    Tcl_DecrRefCount(pathObj);
    if (chan == NULL) {
        Tcl_Panic("Failed to open word dictionary file");
    }
    Tcl_WideInt fileSize = Tcl_Seek(chan, 0, SEEK_END);
    if (fileSize < 0 || Tcl_Seek(chan, 0, SEEK_SET) < 0) {
        Tcl_Panic("Failed to determine word dictionary file size.");
    }
    size_t size = (size_t)fileSize;
    dict->stringPool = Tcl_Alloc(size);
    if (Tcl_Read(chan, dict->stringPool, size) != (Tcl_Size)size) {
        Tcl_Panic("Failed to read word dictionary file.");
    }
    Tcl_Close(NULL, chan);

    /* Pass 1: Track maxBytes and count non-empty, non-comment lines */
    char *p = dict->stringPool;
    char *end = dict->stringPool + size;
    size_t entryCount = 0;

    while (p < end) {
        char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t len = (size_t)(nl - p);
        if (len > 0 && *p != '#') {
            if (len > dict->maxBytes) {
                dict->maxBytes = len;
            }
            entryCount++;
        }
        p = nl + 1;
    }

    if (entryCount > 0) {
        dict->entries = Tcl_Alloc(entryCount * sizeof(Tcl_HashEntry));

        /* Pass 2: Populate hash table entries using (p, len) */
        p = dict->stringPool;
        int isNew;

        while (p < end) {
            char *nl = memchr(p, '\n', (size_t)(end - p));
            size_t len = (size_t)(nl - p);
            if (len > 0 && *p != '#') {
                WordDictKey q = { p, len };
                Tcl_CreateHashEntry(&dict->table, &q, &isNew);
            }
            p = nl + 1;
        }
    }
    if (!exitHandlerRegistered) {
        Tcl_CreateExitHandler(wordDictExitProc, NULL);
        exitHandlerRegistered = 1;
    }
    dict->initialized = 1;
}

/*
 *---------------------------------------------------------------------------
 * TkWordDictInit --
 *
 *      Intialize this module, as opposed to initializing a dict.
 *
 *      All that needs to be done is to save the library path in a static
 *      variable so the dict files can be located.  This requires an interpreter
 *      to read the tk_library variable.  It is called in Tk_Init via the
 *      function Initialize in tkWindow.c.
 *
 *---------------------------------------------------------------------------
 */

void
TkWordDictInit(
    Tcl_Interp *interp)
{
    if (wordDictLibraryDir == NULL) {
        const char *libDir = Tcl_GetVar2(interp, "tk_library", NULL,
                TCL_GLOBAL_ONLY);
        if (libDir != NULL) {
            size_t len = strlen(libDir) + 1;
            wordDictLibraryDir = Tcl_Alloc(len);
            memcpy(wordDictLibraryDir, libDir, len);
        }
    }
}

/*
 *---------------------------------------------------------------------------
 * checkWordDictInitialization --
 *
 *      Initializes an uninitialized WordDict.  Care is taken to avoid
 *      conflicts with other threads.
 *
 *---------------------------------------------------------------------------
 */

static void
checkWordDictInitialization(
    WordDict *dict,
    TkWordDictLanguage language)
{
    /*
     * Ensure that we are not seeing the initialization flag set to 1 before we
     * WordDict is fully initialize by a thread on a different core.
     */
#ifdef _MSC_VER
    int initialized = (int) _InterlockedCompareExchange(
            (volatile long *) &dict->initialized, 0, 0);
#else
    int initialized = __atomic_load_n(&dict->initialized, __ATOMIC_ACQUIRE);
#endif
    /*
     * Return if there is nothing to do.
     */
    if (initialized) {
        return;
    }
    /*
     * Otherwise acquire the mutex before doing the intitialization.
     */
    Tcl_MutexLock(&wordDictMutex);
    /*
     * Check the flag again in case another thread did the initialization while
     * we were waiting for the mutex.
     */
    if (!dict->initialized) {
        initializeWordDict(language);
    /*
     * Ensure that threads on other cores see the changes we just made before they
     * see the initialized flag set to 1.
     */
#ifdef _MSC_VER
        _InterlockedExchange((volatile long *) &dict->initialized, 1);
#else
        __atomic_store_n(&dict->initialized, 1, __ATOMIC_RELEASE);
#endif
    }
    Tcl_MutexUnlock(&wordDictMutex);
}

/*
 *---------------------------------------------------------------------------
 * TkWordDictMaxBytes --
 *
 *    Returns the maximum UTF-8 byte length among words in the dictionary
 *    for the specified language.
 *---------------------------------------------------------------------------
 */
size_t
TkWordDictMaxBytes(
    TkWordDictLanguage language)
{
    if (language < 0 || language >= TK_WORD_DICT_LANGUAGE_COUNT) {
        return 0;
    }
    WordDict *dict = &wordDicts[language];
    checkWordDictInitialization(dict, language);
    return (size_t) dict->maxBytes;
}

/*
 *---------------------------------------------------------------------------
 * TkWordDictContains --
 *
 *      Returns 1 if utf8Key (of length byteLen) exists in the specified
 *      language dictionary, 0 otherwise, initializing and loading that
 *      dictionary on first access.
 *---------------------------------------------------------------------------
 */
int
TkWordDictContains(
    TkWordDictLanguage language,
    const char *utf8Key,
    size_t byteLen)
{
    if (language < 0 || language >= TK_WORD_DICT_LANGUAGE_COUNT) {
        return 0;
    }

    WordDict *dict = &wordDicts[language];
    checkWordDictInitialization(dict, language);
    int found = 0;
    if (byteLen > 0 && byteLen <= dict->maxBytes) {
        WordDictKey key = { utf8Key, byteLen };
        found = (Tcl_FindHashEntry(&dict->table, &key) != NULL);
    }
    return found;
}

/*
 * Local Variables:
 * mode: objc
 * c-basic-offset: 4
 * eval: (c-set-offset 'arglist-intro '+)
 * eval: (c-set-offset 'arglist-cont-nonempty '+)
 * fill-column: 79
 * coding: utf-8
 * End:
 */
