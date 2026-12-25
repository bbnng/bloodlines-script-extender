#ifndef BLSE_PYTHON_API_H
#define BLSE_PYTHON_API_H
// Minimal, dynamically bound view of the game's Python 2.1 C API (vampire_python21.dll).
// We never include Python headers: everything is resolved with GetProcAddress, and the
// only layout assumptions are the Python 2.1 release-build object header (no
// Py_TRACE_REFS; the DLL exports no _Py_RefTotal) and tp_dealloc's slot in PyTypeObject.
#include <windows.h>
namespace blse {
namespace py {
struct Object;
struct Type;
struct Object { long refcnt; Type* type; };
struct Type {
    Object base;      // PyObject_VAR_HEAD: refcnt, type ...
    int size;         // ... ob_size
    const char* name; // tp_name
    int basicsize, itemsize;
    void (__cdecl* dealloc)(Object*);
};
static_assert(sizeof(void*) != 4 || offsetof(Type, dealloc) == 24, "tp_dealloc must be at offset 24 on x86");

typedef Object* (__cdecl* CFunction)(Object* self, Object* args);
struct MethodDef { const char* name; CFunction method; int flags; const char* doc; };
constexpr int meth_varargs = 1;
constexpr int api_version = 1010; // PYTHON_API_VERSION for Python 2.1

struct Api {
    int (__cdecl* IsInitialized)();
    const char* (__cdecl* GetVersion)();
    Object* (__cdecl* InitModule4)(const char*, MethodDef*, const char*, Object*, int);
    Object* (__cdecl* ImportGetModuleDict)();
    Object* (__cdecl* DictGetItemString)(Object*, const char*);
    int (__cdecl* DictDelItemString)(Object*, const char*);
    Object* (__cdecl* ErrOccurred)();
    void (__cdecl* ErrClear)();
    void (__cdecl* ErrPrint)();
    void (__cdecl* ErrSetString)(Object*, const char*);
    int (__cdecl* ErrExceptionMatches)(Object*);
    int (__cdecl* ArgParseTuple)(Object*, const char*, ...);
    Object* (__cdecl* BuildValue)(const char*, ...);
    Object* (__cdecl* StringFromString)(const char*);
    int (__cdecl* CallableCheck)(Object*);
    Object* (__cdecl* CallObjectWithKeywords)(Object*, Object*, Object*);
    // Save-data store (G.blse_data)
    Object* (__cdecl* ImportAddModule)(const char*);                 // borrowed
    Object* (__cdecl* ObjectGetAttrString)(Object*, const char*);   // new reference
    int (__cdecl* ObjectSetAttrString)(Object*, const char*, Object*);
    int (__cdecl* ObjectIsTrue)(Object*);
    Object* (__cdecl* DictNew)();
    int (__cdecl* DictSetItemString)(Object*, const char*, Object*); // does not steal
    Object* (__cdecl* StringFromStringAndSize)(const char*, int);
    int (__cdecl* StringAsStringAndSize)(Object*, char**, int*);
    // Script loader
    Object* (__cdecl* ModuleGetDict)(Object*);                          // borrowed
    Object* (__cdecl* CompileString)(const char*, const char*, int);    // new reference (code object)
    Object* (__cdecl* EvalCode)(Object*, Object*, Object*);             // new reference
    Object* (__cdecl* ImportImportModule)(const char*);                 // new reference
    Object* (__cdecl* RunString)(const char*, int, Object*, Object*);  // new reference
    Object* (__cdecl* ObjectStr)(Object*);                             // new reference
    // Native functions (blse_native)
    Object* (__cdecl* CFunctionNew)(MethodDef*, Object*);   // new reference; the MethodDef must outlive it
    int (__cdecl* TupleSize)(Object*);
    Object* (__cdecl* TupleGetItem)(Object*, int);           // borrowed
    long (__cdecl* IntAsLong)(Object*);
    Object* (__cdecl* IntFromLong)(long);
    double (__cdecl* FloatAsDouble)(Object*);
    Object* (__cdecl* FloatFromDouble)(double);
    long (__cdecl* LongAsLong)(Object*);                     // sets OverflowError when out of range
    Object* (__cdecl* ListNew)(int);                         // new reference
    int (__cdecl* ListAppend)(Object*, Object*);             // does not steal
    // JSON files (b0.5.40)
    int (__cdecl* ListSize)(Object*);
    Object* (__cdecl* ListGetItem)(Object*, int);            // borrowed
    int (__cdecl* DictNext)(Object*, int*, Object**, Object**); // borrowed key and value
    Type* ListType;           // &PyList_Type
    Type* TupleType;          // &PyTuple_Type
    Type* IntType;            // &PyInt_Type
    Type* FloatType;          // &PyFloat_Type
    Type* LongType;           // &PyLong_Type
    Type* DictType;           // &PyDict_Type (exact type checks; subclasses do not exist in 2.1)
    Type* StringType;         // &PyString_Type
    Object** ExcTypeError;    // exported data: PyObject* variables
    Object** ExcValueError;
    Object** ExcRuntimeError;
    Object** ExcSystemExit;
    Object* None;             // &_Py_NoneStruct
    // Optional (b0.5.37): &_PyThreadState_Current. Python 2.1 PyThreadState: +8 frame, +0xc recursion_depth.
    void** ThreadStateCurrent;
    // Optional: Troika's own. Python's stdout and stderr go into a pipe of 4 KB inside the process;
    // this prints what is in it to the game console and empties it.
    void (__cdecl* FlushConsoleOutput)();
    // Optional: PyDict_GetItem (borrowed, zero-allocation lookup with pre-hashed key objects).
    Object* (__cdecl* DictGetItem)(Object*, Object*);
};

// Resolves every entry or returns false (no partial tables). `missing` names the first absent export.
bool load(HMODULE dll, Api& api, const char** missing = nullptr);

inline void incref(Object* o) { if (o) ++o->refcnt; }
inline void decref(Object* o) { if (o && --o->refcnt == 0) o->type->dealloc(o); }
}
}
#endif
