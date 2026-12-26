// Copyright 2026 Curren Lumi Project.
// Use of this source code is governed by a BSD-style license.

#ifndef MOZC_WIN32_TIP_TIP_CONTEXT_FOCUS_H_
#define MOZC_WIN32_TIP_TIP_CONTEXT_FOCUS_H_

#ifdef _WIN32
#include <msctf.h>
#include <wil/com.h>
#include <windows.h>
#endif

namespace mozc::win32::tsf {

// A missing identity is inconclusive. Only reject a known mismatch with
// both ends of the TSF context stack.
inline bool MayUpdateContext(const void* context, const void* base,
                             const void* top) {
  return !context || !base || !top || context == base || context == top;
}

#ifdef _WIN32
// COM only guarantees a stable identity for the canonical IUnknown pointer.
inline wil::com_ptr_nothrow<IUnknown> ContextIdentity(IUnknown* object) {
  wil::com_ptr_nothrow<IUnknown> identity;
  if (object) {
    object->QueryInterface(IID_PPV_ARGS(identity.put()));
  }
  return identity;
}

inline bool MayUpdateFocusedContext(ITfThreadMgr* manager, ITfContext* context) {
  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  if (!manager || FAILED(manager->GetFocus(&document)) || !document) {
    return true;
  }
  wil::com_ptr_nothrow<ITfContext> base;
  wil::com_ptr_nothrow<ITfContext> top;
  if (FAILED(document->GetBase(&base)) || FAILED(document->GetTop(&top))) {
    return true;
  }
  return MayUpdateContext(ContextIdentity(context).get(),
                          ContextIdentity(base.get()).get(),
                          ContextIdentity(top.get()).get());
}

inline bool MayRunDelayedCommand(ITfThreadMgr* manager, ITfContext* context) {
  BOOL focused = FALSE;
  if (!manager || FAILED(manager->IsThreadFocus(&focused))) {
    return true;
  }
  return focused && MayUpdateFocusedContext(manager, context);
}
#endif  // _WIN32

}  // namespace mozc::win32::tsf

#endif  // MOZC_WIN32_TIP_TIP_CONTEXT_FOCUS_H_
