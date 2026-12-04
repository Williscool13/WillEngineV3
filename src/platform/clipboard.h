//
// Created by William on 2026-09-30.
//

#ifndef WILL_ENGINE_CLIPBOARD_H
#define WILL_ENGINE_CLIPBOARD_H

#include <string_view>

#include "core/containers/vector.h"

namespace Platform
{
/**
 *
 * @param owner native window that owns the clipboard while it is open
 * @param text
 * @param privateFormat
 * @return
 */
bool SetClipboardText(void* owner, std::string_view text, const char* privateFormat = nullptr);

/**
 *
 * @param owner
 * @param out appended w/ contents of clipboard
 * @param privateFormat
 * @return
 */
bool GetClipboardText(void* owner, Core::Vector<char>& out, const char* privateFormat = nullptr);

/**
 *
 * @param privateFormat
 * @return
 */
bool HasClipboardText(const char* privateFormat = nullptr);
}

#endif //WILL_ENGINE_CLIPBOARD_H
