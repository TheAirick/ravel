#include "importer/ImportPlanner.h"

#include "importer/ImportSafety.h"

#include <QHash>
#include <QSet>

namespace Ravel {

namespace {

class PlanBuilder {
public:
    explicit PlanBuilder(QSet<QString> const* existingKeys, bool enforceItemCap)
        : m_existingKeys(existingKeys)
        , m_enforceItemCap(enforceItemCap)
    {
    }

    void addEssentials(QVector<ImportNode> const& essentials)
    {
        for (ImportNode const& node : essentials) {
            if (node.kind != ImportNode::Kind::Bookmark)
                continue;
            if (!canAcceptBookmark(node.url))
                continue;
            commitItem(node.url, node.title, {}, /*forcePinned=*/false, /*isEssential=*/true, /*forceToday=*/false);
        }
    }

    void processSection(ImportNode const& root, QString const& wrapperFolderName, bool forcePinnedItems = false)
    {
        if (root.children.isEmpty())
            return;

        if (wrapperFolderName.isEmpty()) {
            // Toolbar: loose bookmarks go top-level; child folders become top-level folders.
            for (ImportNode const& child : root.children) {
                if (child.kind == ImportNode::Kind::Bookmark) {
                    addBookmark(child.url, child.title, {}, forcePinnedItems);
                } else {
                    walkFolderSubtree(child, /*topFolderName=*/child.title, /*subPath=*/{}, forcePinnedItems);
                }
            }
        } else {
            // Other / Menu / Mobile: everything sits under the named top-level folder.
            QString const topName = sanitizeFolderName(wrapperFolderName);
            for (ImportNode const& child : root.children) {
                if (child.kind == ImportNode::Kind::Bookmark) {
                    if (!canAcceptBookmark(child.url))
                        continue;
                    QString const key = ensureTopFolder(topName, forcePinnedItems);
                    commitItem(child.url, child.title, key, forcePinnedItems, false, false);
                } else {
                    walkFolderSubtree(child, topName, { child.title }, forcePinnedItems);
                }
            }
        }
    }

    void addPinnedTabs(QStringList const& urls)
    {
        for (QString const& url : urls) {
            if (!canAcceptBookmark(url))
                continue;
            QString const title = sanitizeImportTitle({}, url);
            commitItem(url, title, {}, /*forcePinned=*/true, /*isEssential=*/false, /*forceToday=*/false);
        }
    }

    void addOpenTabs(QVector<ImportNode> const& openTabs)
    {
        for (ImportNode const& node : openTabs) {
            if (node.kind != ImportNode::Kind::Bookmark)
                continue;
            if (!canAcceptBookmark(node.url))
                continue;
            commitItem(node.url, node.title, {}, /*forcePinned=*/false, /*isEssential=*/false, /*forceToday=*/true);
        }
    }

    ImportPlan finalize(ImportCounts const& sourceCounts)
    {
        ImportPlan plan;
        plan.counts = sourceCounts;
        plan.counts.skippedOverLimit = m_skippedOverLimit;

        // Collect all folder keys referenced by kept items (and their parents).
        QSet<QString> usedKeys;
        QHash<QString, QString> parentByKey;
        for (ImportPlanFolder const& f : m_folders)
            parentByKey.insert(f.key, f.parentKey);

        for (ImportPlanItem const& item : m_items) {
            if (!item.folderKey.isEmpty()) {
                usedKeys.insert(item.folderKey);
                QString const p = parentByKey.value(item.folderKey);
                if (!p.isEmpty())
                    usedKeys.insert(p);
            }
        }

        plan.folders.reserve(usedKeys.size());
        for (ImportPlanFolder const& f : m_folders) {
            if (usedKeys.contains(f.key))
                plan.folders.append(f);
        }
        plan.items = std::move(m_items);

        int regularBookmarks = 0;
        int pinnedCount = 0;
        int essentialCount = 0;
        int openTabCount = 0;
        for (ImportPlanItem const& item : plan.items) {
            if (item.isEssential)
                ++essentialCount;
            else if (item.forceToday)
                ++openTabCount;
            else if (item.forcePinned)
                ++pinnedCount;
            else
                ++regularBookmarks;
        }
        plan.counts.folders = static_cast<int>(plan.folders.size());
        plan.counts.bookmarks = regularBookmarks;
        plan.counts.pinned = pinnedCount;
        plan.counts.essentials = essentialCount;
        plan.counts.openTabs = openTabCount;
        return plan;
    }

private:
    QString ensureTopFolder(QString const& rawName, bool forcePinned)
    {
        QString const clean = sanitizeFolderName(rawName);
        QString const lookup = clean.toLower();
        auto it = m_topFolderByLowerName.constFind(lookup);
        if (it != m_topFolderByLowerName.constEnd())
            return it.value();

        if (m_folders.size() >= ImportLimits::kMaxImportedFolders)
            return {}; // Cap hit: flatten to top-level

        QString const key = QStringLiteral("f-%1").arg(++m_nextFolderSeq);
        m_folders.append(ImportPlanFolder { key, clean, {}, forcePinned });
        m_topFolderByLowerName.insert(lookup, key);
        return key;
    }

    QString ensureSubFolder(QString const& parentKey, QStringList const& subPath, bool forcePinned)
    {
        if (parentKey.isEmpty() || subPath.isEmpty())
            return parentKey;

        QString const subName = (subPath.size() == 1)
            ? sanitizeFolderName(subPath.first())
            : formatFlattenedFolderName(subPath);
        QString const lookup = parentKey + QLatin1Char('\x1f') + subName.toLower();
        auto it = m_subFolderByKey.constFind(lookup);
        if (it != m_subFolderByKey.constEnd())
            return it.value();

        if (m_folders.size() >= ImportLimits::kMaxImportedFolders)
            return parentKey; // Cap hit: flatten into kept parent ancestor

        QString const key = QStringLiteral("f-%1").arg(++m_nextFolderSeq);
        m_folders.append(ImportPlanFolder { key, subName, parentKey, forcePinned });
        m_subFolderByKey.insert(lookup, key);
        return key;
    }

    // Iterative walk of a folder subtree (zero recursion).
    void walkFolderSubtree(
        ImportNode const& startFolder,
        QString const& topFolderName,
        QStringList const& initialSubPath,
        bool forcePinned)
    {
        struct Frame {
            ImportNode const* node { nullptr };
            int nextChild { 0 };
            QStringList subPath;
        };

        QVector<Frame> stack;
        stack.reserve(16);
        stack.append(Frame { &startFolder, 0, initialSubPath });

        while (!stack.isEmpty()) {
            Frame& top = stack.last();
            if (top.nextChild >= top.node->children.size()) {
                stack.removeLast();
                continue;
            }
            ImportNode const& child = top.node->children.at(top.nextChild++);
            if (child.kind == ImportNode::Kind::Bookmark) {
                if (!canAcceptBookmark(child.url))
                    continue;
                QString const topKey = ensureTopFolder(topFolderName, forcePinned);
                QString const targetKey = top.subPath.isEmpty()
                    ? topKey
                    : ensureSubFolder(topKey, top.subPath, forcePinned);
                commitItem(child.url, child.title, targetKey, forcePinned, false, false);
            } else {
                QStringList nextSub = top.subPath;
                nextSub.append(child.title);
                stack.append(Frame { &child, 0, std::move(nextSub) });
            }
        }
    }

    bool canAcceptBookmark(QString const& url)
    {
        if (url.isEmpty())
            return false;
        QString const dedupKey = importDedupKey(url);
        if (m_existingKeys && m_existingKeys->contains(dedupKey))
            return false;
        if (m_seenKeys.contains(dedupKey))
            return false;
        if (m_enforceItemCap && m_items.size() >= ImportLimits::kMaxImportedItems) {
            ++m_skippedOverLimit;
            return false;
        }
        return true;
    }

    void commitItem(
        QString const& url,
        QString const& title,
        QString const& folderKey,
        bool forcePinned,
        bool isEssential,
        bool forceToday)
    {
        m_seenKeys.insert(importDedupKey(url));
        m_items.append(ImportPlanItem { url, title, folderKey, forcePinned, isEssential, forceToday });
    }

    void addBookmark(QString const& url, QString const& title, QString const& folderKey, bool forcePinned)
    {
        if (!canAcceptBookmark(url))
            return;
        commitItem(url, title, folderKey, forcePinned, false, false);
    }

    QSet<QString> const* m_existingKeys { nullptr };
    bool m_enforceItemCap { true };
    QSet<QString> m_seenKeys;
    QVector<ImportPlanFolder> m_folders;
    QVector<ImportPlanItem> m_items;
    QHash<QString, QString> m_topFolderByLowerName;
    QHash<QString, QString> m_subFolderByKey;
    int m_nextFolderSeq { 0 };
    int m_skippedOverLimit { 0 };
};

} // namespace

ImportPlan buildImportPlan(
    ImportTree const& tree,
    QSet<QString> const* existingDedupKeys,
    bool enforceItemCap,
    ImportPlanOptions const& options)
{
    PlanBuilder builder(existingDedupKeys, enforceItemCap);
    if (options.includeEssentials)
        builder.addEssentials(tree.essentials);
    bool const isArdia = (tree.kind == ImportProfileKind::ArdiaSession);
    builder.processSection(tree.toolbar, isArdia ? QString() : options.toolbarFolder, isArdia);
    builder.processSection(tree.other, QStringLiteral("Other Bookmarks"));
    builder.processSection(tree.menu, QStringLiteral("Bookmarks Menu"));
    builder.processSection(tree.mobile, QStringLiteral("Mobile Bookmarks"));
    builder.addPinnedTabs(tree.pinnedTabUrls);
    if (options.includeOpenTabs)
        builder.addOpenTabs(tree.openTabs);
    return builder.finalize(tree.counts);
}

} // namespace Ravel
