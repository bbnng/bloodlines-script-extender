#include "python_api.h"
namespace blse {
namespace py {
namespace {
template <class T> bool bind(HMODULE dll, T& slot, const char* name, const char** missing) {
    slot = reinterpret_cast<T>(GetProcAddress(dll, name));
    if (!slot && missing && !*missing) *missing = name;
    return slot != nullptr;
}
}
bool load(HMODULE dll, Api& a, const char** missing) {
    if (missing) *missing = nullptr;
    if (!dll) return false;
    Api t = {};
    bool ok = true;
    ok &= bind(dll, t.IsInitialized, "Py_IsInitialized", missing);
    ok &= bind(dll, t.GetVersion, "Py_GetVersion", missing);
    ok &= bind(dll, t.InitModule4, "Py_InitModule4", missing);
    ok &= bind(dll, t.ImportGetModuleDict, "PyImport_GetModuleDict", missing);
    ok &= bind(dll, t.DictGetItemString, "PyDict_GetItemString", missing);
    ok &= bind(dll, t.DictDelItemString, "PyDict_DelItemString", missing);
    ok &= bind(dll, t.ErrOccurred, "PyErr_Occurred", missing);
    ok &= bind(dll, t.ErrClear, "PyErr_Clear", missing);
    ok &= bind(dll, t.ErrPrint, "PyErr_Print", missing);
    ok &= bind(dll, t.ErrSetString, "PyErr_SetString", missing);
    ok &= bind(dll, t.ErrExceptionMatches, "PyErr_ExceptionMatches", missing);
    ok &= bind(dll, t.ArgParseTuple, "PyArg_ParseTuple", missing);
    ok &= bind(dll, t.BuildValue, "Py_BuildValue", missing);
    ok &= bind(dll, t.StringFromString, "PyString_FromString", missing);
    ok &= bind(dll, t.CallableCheck, "PyCallable_Check", missing);
    ok &= bind(dll, t.CallObjectWithKeywords, "PyEval_CallObjectWithKeywords", missing);
    ok &= bind(dll, t.ImportAddModule, "PyImport_AddModule", missing);
    ok &= bind(dll, t.ObjectGetAttrString, "PyObject_GetAttrString", missing);
    ok &= bind(dll, t.ObjectSetAttrString, "PyObject_SetAttrString", missing);
    ok &= bind(dll, t.ObjectIsTrue, "PyObject_IsTrue", missing);
    ok &= bind(dll, t.DictNew, "PyDict_New", missing);
    ok &= bind(dll, t.DictSetItemString, "PyDict_SetItemString", missing);
    ok &= bind(dll, t.StringFromStringAndSize, "PyString_FromStringAndSize", missing);
    ok &= bind(dll, t.StringAsStringAndSize, "PyString_AsStringAndSize", missing);
    ok &= bind(dll, t.ModuleGetDict, "PyModule_GetDict", missing);
    ok &= bind(dll, t.CompileString, "Py_CompileString", missing);
    ok &= bind(dll, t.EvalCode, "PyEval_EvalCode", missing);
    ok &= bind(dll, t.ImportImportModule, "PyImport_ImportModule", missing);
    ok &= bind(dll, t.RunString, "PyRun_String", missing);
    ok &= bind(dll, t.ObjectStr, "PyObject_Str", missing);
    ok &= bind(dll, t.CFunctionNew, "PyCFunction_New", missing);
    ok &= bind(dll, t.TupleSize, "PyTuple_Size", missing);
    ok &= bind(dll, t.TupleGetItem, "PyTuple_GetItem", missing);
    ok &= bind(dll, t.IntAsLong, "PyInt_AsLong", missing);
    ok &= bind(dll, t.IntFromLong, "PyInt_FromLong", missing);
    ok &= bind(dll, t.FloatAsDouble, "PyFloat_AsDouble", missing);
    ok &= bind(dll, t.FloatFromDouble, "PyFloat_FromDouble", missing);
    ok &= bind(dll, t.LongAsLong, "PyLong_AsLong", missing);
    ok &= bind(dll, t.ListNew, "PyList_New", missing);
    ok &= bind(dll, t.ListAppend, "PyList_Append", missing);
    ok &= bind(dll, t.ListSize, "PyList_Size", missing);
    ok &= bind(dll, t.ListGetItem, "PyList_GetItem", missing);
    ok &= bind(dll, t.DictNext, "PyDict_Next", missing);
    ok &= bind(dll, t.ListType, "PyList_Type", missing);
    ok &= bind(dll, t.TupleType, "PyTuple_Type", missing);
    ok &= bind(dll, t.IntType, "PyInt_Type", missing);
    ok &= bind(dll, t.FloatType, "PyFloat_Type", missing);
    ok &= bind(dll, t.LongType, "PyLong_Type", missing);
    ok &= bind(dll, t.DictType, "PyDict_Type", missing);
    ok &= bind(dll, t.StringType, "PyString_Type", missing);
    ok &= bind(dll, t.ExcTypeError, "PyExc_TypeError", missing);
    ok &= bind(dll, t.ExcValueError, "PyExc_ValueError", missing);
    ok &= bind(dll, t.ExcRuntimeError, "PyExc_RuntimeError", missing);
    ok &= bind(dll, t.ExcSystemExit, "PyExc_SystemExit", missing);
    ok &= bind(dll, t.None, "_Py_NoneStruct", missing);
    // A trace-refs (debug) interpreter has a different object header; refuse it.
    if (ok && GetProcAddress(dll, "_Py_RefTotal")) { if (missing) *missing = "(debug Python build is unsupported)"; ok = false; }
    t.ThreadStateCurrent = reinterpret_cast<void**>(GetProcAddress(dll, "_PyThreadState_Current")); // optional
    t.FlushConsoleOutput = reinterpret_cast<void (__cdecl*)()>(GetProcAddress(dll, "Py_FlushConsoleOutput")); // optional
    t.DictGetItem = reinterpret_cast<Object* (__cdecl*)(Object*, Object*)>(GetProcAddress(dll, "PyDict_GetItem")); // optional
    if (ok) a = t;
    return ok;
}
}
}
