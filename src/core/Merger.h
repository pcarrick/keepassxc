/*
 *  Copyright (C) 2018 KeePassXC Team <team@keepassxc.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 2 or (at your option)
 *  version 3 of the License.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef KEEPASSXC_MERGER_H
#define KEEPASSXC_MERGER_H

#include "core/Group.h"

#include <QHash>

class Database;
class Entry;

class Merger : public QObject
{
    Q_OBJECT
public:
    Merger(const Database* sourceDb, Database* targetDb);
    Merger(const Group* sourceGroup, Group* targetGroup);
    void setForcedMergeMode(Group::MergeMode mode);
    void resetForcedMergeMode();
    void setSkipDatabaseCustomData(bool state);

    class Change
    {
    public:
        enum class Type
        {
            Unspecified,
            Added,
            Modified,
            Moved,
            Deleted,
            Metadata,
        };

        // What happens to an existing entry when both databases changed it
        enum class Outcome
        {
            None,
            IncomingReplacesCurrent,
            IncomingAddedToHistory,
            IncomingHistoryOnly,
            SameTimestampConflict,
            // Deletion rows (merge window only): yours was edited after the incoming deletion
            TargetNewerThanDeletion,
            // An "Added" row for an item that is deleted in yours (merge window only)
            DeletedInTarget,
        };

        // The value the merge compared to decide what happens to the item
        enum class DecidedBy
        {
            None,
            ModificationTime,
            LocationChanged,
            History,
            NotInTarget,
            DeletionTime,
            ParentDeleted,
        };

        Change(Type type, QString details);
        Change(Type type, const Group& group, QString details = "");
        Change(Type type, const Entry& entry, QString details = "");
        Change(Type type, const Entry& entry, Outcome outcome, QString details);
        explicit Change(QString details = "");

        [[nodiscard]] Type type() const;
        [[nodiscard]] QString typeString() const;
        [[nodiscard]] const QString& title() const;
        [[nodiscard]] const QString& group() const;
        [[nodiscard]] const QUuid& uuid() const;
        [[nodiscard]] const QString& details() const;
        [[nodiscard]] Outcome outcome() const;
        // True when the change is about a group rather than an entry
        [[nodiscard]] bool isGroup() const;
        // Last modification time on each side (null when that side has no such item);
        // for deletions, the incoming time is the deletion time
        [[nodiscard]] const QDateTime& targetTime() const;
        [[nodiscard]] const QDateTime& sourceTime() const;
        Change& setTimes(const QDateTime& targetTime, const QDateTime& sourceTime);
        [[nodiscard]] DecidedBy decidedBy() const;
        Change& setDecidedBy(DecidedBy decidedBy);
        // Older versions the history limits (Database Settings) drop because of this merge,
        // from the current (target) and the incoming (source) side
        [[nodiscard]] int droppedTargetHistory() const;
        [[nodiscard]] int droppedSourceHistory() const;
        Change& setDroppedHistory(int target, int source);
        // The group path shown for the item: where it is in the target database before the merge
        Change& setGroup(const QString& group);
        Change& setOutcome(Outcome outcome);
        // Warning text when older versions are dropped, empty otherwise
        [[nodiscard]] QString droppedHistoryString() const;
        [[nodiscard]] QString outcomeString() const;

        [[nodiscard]] QString toString() const;
        void merge();

        // Identifies a row for the merge window's checkboxes: an item can have a Moved and a contents row
        struct Key
        {
            QUuid uuid;
            Type type{Type::Unspecified};
            bool isGroup{false};
            bool operator==(const Key& other) const = default;
        };
        [[nodiscard]] Key key() const;
        // Whether the row is ticked unless chosen otherwise: everything a merge did before is ticked;
        // a same-time conflict (yours kept) and a deletion are not
        [[nodiscard]] bool tickedByDefault() const;

        bool operator==(const Change& other) const;
        bool operator!=(const Change& other) const;

    private:
        Type m_type{Type::Unspecified};
        QString m_title;
        QString m_group;
        QUuid m_uuid;
        QString m_details;
        Outcome m_outcome{Outcome::None};
        bool m_isGroup{false};
        DecidedBy m_decidedBy{DecidedBy::None};
        int m_droppedTargetHistory{0};
        int m_droppedSourceHistory{0};
        QDateTime m_targetTime;
        QDateTime m_sourceTime;
    };

    using ChangeList = QList<Change>;

    ChangeList merge(bool dryRun = false);
    // The rows ticked (true) or unticked (false) in the merge window; rows not listed keep their default
    // (Change::tickedByDefault). An unticked row's change isn't made; a ticked conflict takes the incoming
    // version. The merge still reports every row, so a real merge reports the same rows as its preview.
    // Calling it (also with no rows, for a preview) turns on the merge window's handling of deletions in
    // Synchronize mode: each deletion is a row, applied only when ticked, and an item deleted in yours but
    // still in incoming is a "deleted in yours" row instead of being added and deleted again
    void setSelection(const QHash<Change::Key, bool>& ticked);
    // Details of the Metadata row reported when the list of deleted items changes
    static QString deletedObjectsDetails();

private:
    struct MergeContext
    {
        QPointer<const Database> m_sourceDb;
        QPointer<Database> m_targetDb;
        QPointer<const Group> m_sourceRootGroup;
        QPointer<Group> m_targetRootGroup;
        QPointer<const Group> m_sourceGroup;
        QPointer<Group> m_targetGroup;
    };

    ChangeList mergeGroup(const MergeContext& context);
    ChangeList mergeDeletions(const MergeContext& context);
    // mergeDeletions for the merge window: a row for every deletion, applied only when ticked
    ChangeList mergeSelectedDeletions(const MergeContext& context);
    ChangeList mergeMetadata(const MergeContext& context);
    // Versions dropped by the history limits because of a merge
    struct DroppedHistory
    {
        int target = 0;
        int source = 0;
    };
    bool mergeHistory(const Entry* sourceEntry,
                      Entry* targetEntry,
                      Group::MergeMode mergeMethod,
                      const int maxItems,
                      DroppedHistory* dropped = nullptr);
    void moveEntry(Entry* entry, Group* targetGroup);
    void moveGroup(Group* group, Group* targetGroup);
    // remove an entry without a trace in the deletedObjects - needed for elimination of cloned entries
    void eraseEntry(Entry* entry);
    // remove an entry without a trace in the deletedObjects - needed for elimination of cloned entries
    void eraseGroup(Group* group);
    ChangeList resolveEntryConflict(const MergeContext& context, const Entry* existingEntry, Entry* otherEntry);
    ChangeList resolveGroupConflict(const MergeContext& context, const Group* existingGroup, Group* otherGroup);
    Merger::ChangeList resolveEntryConflict_MergeHistories(const MergeContext& context,
                                                           const Entry* sourceEntry,
                                                           Entry* targetEntry,
                                                           Group::MergeMode mergeMethod);

private:
    MergeContext m_context;
    Group::MergeMode m_mode;
    bool m_skipCustomData = false;
    bool m_dryRun = false;
    // Where each target group and entry is before the merge. A real merge moves and renames items as it
    // goes, so rows use these paths to report the same as the preview: things as they are now
    QHash<QUuid, QString> m_originalGroupPaths;
    QHash<QUuid, QString> m_originalEntryPaths;
    void recordOriginalPaths();
    QString originalPath(const Group* group) const;
    QString originalPath(const Entry* entry) const;

    QHash<Change::Key, bool> m_selection;
    // setSelection was called: the merge window's rules for deletions apply (see setSelection)
    bool m_selectionActive = false;
    // Deletions are merged (Synchronize mode) with the merge window's rules
    bool m_selectDeletions = false;
    // Your deletion times, and the items deleted in yours but still in incoming (true for a group)
    QHash<QUuid, QDateTime> m_targetDeletionTimes;
    QHash<QUuid, bool> m_deletedInTarget;
    // Don't log conflict warnings (while working out a row before making the change)
    bool m_quiet = false;
    bool isTicked(const Change::Key& key, bool tickedByDefault) const;
    bool isTicked(const Change& change) const;
    // Replace yours with a copy of the incoming entry (with both histories); keepYoursInHistory adds
    // your current version to its history even when both have the same modification time
    void takeIncoming(const Entry* sourceEntry,
                      Entry* targetEntry,
                      Group::MergeMode mergeMethod,
                      int maxItems,
                      bool keepYoursInHistory);

    // Makes the merge behave like a dry run for an unticked row's change, until it goes out of scope
    class SkipScope
    {
    public:
        SkipScope(Merger* merger, bool skip)
            : m_merger(merger)
            , m_wasDryRun(merger->m_dryRun)
        {
            m_merger->m_dryRun = m_wasDryRun || skip;
        }
        ~SkipScope()
        {
            m_merger->m_dryRun = m_wasDryRun;
        }
        Q_DISABLE_COPY(SkipScope)

    private:
        Merger* m_merger;
        bool m_wasDryRun;
    };
};

inline size_t qHash(const Merger::Change::Key& key, size_t seed = 0)
{
    return qHashMulti(seed, key.uuid, static_cast<int>(key.type), key.isGroup);
}

#endif // KEEPASSXC_MERGER_H
