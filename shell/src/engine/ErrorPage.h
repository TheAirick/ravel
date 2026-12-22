#pragma once

#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"

#include <LibURL/URL.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ViewImplementation.h>

namespace Ravel {

// The page on show is the engine's own page about a visit that failed ("Can't reach ..."), a certificate
// warning or an empty error answer. Its title and icon say nothing about the site. The engine tells them
// apart the same way for its own history (shows_error_page in LibWebView's WebContentPage.cpp).
inline bool showsErrorPage(RavelWebViewItem const* view)
{
    auto const* page = view ? view->pageViewPtr() : nullptr;
    return page && page->has_traversable()
        && page->traversable().active_document().creation_url() == URL::about_error();
}

// The address of the page on show. While one page replaces another, its title arrives before the item's own
// url() changes.
inline QString shownPageUrl(RavelWebViewItem const* view)
{
    auto const* page = view ? view->pageViewPtr() : nullptr;
    if (page && page->has_traversable())
        return qstring_from_ak_string(page->url().serialize());
    return view ? view->url() : QString();
}

}
