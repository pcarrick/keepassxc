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

#include "Merger.h"

#include "core/Global.h"
#include "core/Metadata.h"
#include "core/Tools.h"

#include <QScopedValueRollback>
#include <QSet>

Merger::Change::Change(Type type, QString details)
    : m_type{type}
    , m_details{std::move(details)}
{
}

Merger::Change::Change(Type type, const Group& group, QString details)
    : m_type{type}
    , m_group{group.fullPath()}
    , m_uuid{group.uuid()}
    , m_details{std::move(details)}
    , m_isGroup{true}
{
}
Merger::Change::Change(Type type, const Entry& entry, QString details)
    : m_type{type}
    , m_title{entry.title()}
    , m_uuid{entry.uuid()}
    , m_details{std::move(details)}
{
    if (const auto* group = entry.group()) {
        m_group = group->fullPath();
    }
}
Merger::Change::Change(Type type, const Entry& entry, Outcome outcome, QString details)
    : Change(type, entry, std::move(details))
{
    m_outcome = outcome;
}
Merger::Change::Change(QString details)
    : m_details{std::move(details)}
{
}

// The times are display information only and are left out of the comparison: for deletions the
// target item can already have been replaced by an earlier merge step in a real (non dry) run
bool Merger::Change::operator==(const Merger::Change& other) const
{
    return m_type == other.m_type && m_group == other.m_group && m_title == other.m_title && m_uuid == other.m_uuid
           && m_details == other.m_details && m_outcome == other.m_outcome;
}

Merger::Change::Key Merger::Change::key() const
{
    return {m_uuid, m_type, m_isGroup};
}

bool Merger::Change::tickedByDefault() const
{
    return m_outcome != Outcome::SameTimestampConflict && m_type != Type::Deleted;
}

void Merger::setSelection(const QHash<Change::Key, bool>& ticked)
{
    m_selection = ticked;
    m_selectionActive = true;
}

bool Merger::isTicked(const Change::Key& key, bool tickedByDefault) const
{
    return m_selection.value(key, tickedByDefault);
}

bool Merger::isTicked(const Change& change) const
{
    return isTicked(change.key(), change.tickedByDefault());
}

bool Merger::Change::operator!=(const Merger::Change& other) const
{
    return !(*this == other);
}

Merger::Change::Type Merger::Change::type() const
{
    return m_type;
}
const QString& Merger::Change::title() const
{
    return m_title;
}
const QString& Merger::Change::group() const
{
    return m_group;
}
const QUuid& Merger::Change::uuid() const
{
    return m_uuid;
}
const QString& Merger::Change::details() const
{
    return m_details;
}
Merger::Change::Outcome Merger::Change::outcome() const
{
    return m_outcome;
}

bool Merger::Change::isGroup() const
{
    return m_isGroup;
}
const QDateTime& Merger::Change::targetTime() const
{
    return m_targetTime;
}
const QDateTime& Merger::Change::sourceTime() const
{
    return m_sourceTime;
}
Merger::Change& Merger::Change::setTimes(const QDateTime& targetTime, const QDateTime& sourceTime)
{
    m_targetTime = targetTime;
    m_sourceTime = sourceTime;
    return *this;
}

Merger::Change::DecidedBy Merger::Change::decidedBy() const
{
    return m_decidedBy;
}

Merger::Change& Merger::Change::setDecidedBy(DecidedBy decidedBy)
{
    m_decidedBy = decidedBy;
    return *this;
}

int Merger::Change::droppedTargetHistory() const
{
    return m_droppedTargetHistory;
}

int Merger::Change::droppedSourceHistory() const
{
    return m_droppedSourceHistory;
}

Merger::Change& Merger::Change::setOutcome(Outcome outcome)
{
    m_outcome = outcome;
    return *this;
}

Merger::Change& Merger::Change::setGroup(const QString& group)
{
    m_group = group;
    return *this;
}

void Merger::recordOriginalPaths()
{
    m_originalGroupPaths.clear();
    m_originalEntryPaths.clear();
    if (!m_context.m_targetRootGroup) {
        return;
    }
    for (const Group* group : m_context.m_targetRootGroup->groupsRecursive(true)) {
        m_originalGroupPaths.insert(group->uuid(), group->fullPath());
        for (const Entry* entry : group->entries()) {
            m_originalEntryPaths.insert(entry->uuid(), group->fullPath());
        }
    }
}

// The path of a target group before the merge, for items the merge doesn't know yet the current one
QString Merger::originalPath(const Group* group) const
{
    return m_originalGroupPaths.value(group->uuid(), group->fullPath());
}

// The path of the group a target entry was in before the merge
QString Merger::originalPath(const Entry* entry) const
{
    if (const auto it = m_originalEntryPaths.constFind(entry->uuid()); it != m_originalEntryPaths.constEnd()) {
        return it.value();
    }
    return entry->group() ? entry->group()->fullPath() : QString();
}

Merger::Change& Merger::Change::setDroppedHistory(int target, int source)
{
    m_droppedTargetHistory = target;
    m_droppedSourceHistory = source;
    return *this;
}

QString Merger::Change::droppedHistoryString() const
{
    if (m_droppedTargetHistory > 0 && m_droppedSourceHistory > 0) {
        return tr("History limit: %1 of your and %2 incoming older versions will be dropped")
            .arg(m_droppedTargetHistory)
            .arg(m_droppedSourceHistory);
    }
    if (m_droppedTargetHistory > 0) {
        return tr("History limit: %n of your older version(s) will be dropped", "", m_droppedTargetHistory);
    }
    if (m_droppedSourceHistory > 0) {
        return tr("History limit: %n incoming older version(s) will be dropped", "", m_droppedSourceHistory);
    }
    return {};
}

QString Merger::Change::outcomeString() const
{
    switch (m_outcome) {
    case Outcome::IncomingReplacesCurrent:
        return tr("Overwrite from new version, history added");
    case Outcome::IncomingAddedToHistory:
        return tr("Current version kept, history added");
    case Outcome::IncomingHistoryOnly:
        return tr("Current version kept, only history added");
    case Outcome::SameTimestampConflict:
        return tr("Conflict, requires manual edit");
    case Outcome::TargetNewerThanDeletion:
        return tr("Kept, changed after the deletion");
    case Outcome::DeletedInTarget:
        return tr("Deleted in the current database");
    case Outcome::None:
        break;
    }
    return {};
}

QString Merger::Change::typeString() const
{
    switch (m_type) {
    case Type::Added:
        return tr("Added");
    case Type::Modified:
        return tr("Modified");
    case Type::Moved:
        return tr("Moved");
    case Type::Deleted:
        return tr("Deleted");
    case Type::Metadata:
        return "Metadata";
    case Type::Unspecified:
        return "";
    default:
        return "?";
    }
}

QString Merger::Change::toString() const
{
    QString result;
    if (m_type != Type::Unspecified) {
        result += QString("%1: ").arg(typeString());
    }
    if (!m_group.isEmpty()) {
        result += QString("'%1'").arg(m_group);
    }
    if (!m_title.isEmpty()) {
        result += QString("/'%1'").arg(m_title);
    }
    if (!m_uuid.isNull()) {
        result += QString(" [%1]").arg(m_uuid.toString());
    }
    QStringList notes;
    if (!m_details.isEmpty()) {
        notes << m_details;
    }
    if (m_outcome != Outcome::None) {
        notes << outcomeString();
    }
    if (const auto dropped = droppedHistoryString(); !dropped.isEmpty()) {
        notes << dropped;
    }
    if (!notes.isEmpty()) {
        result += QString(" (%1)").arg(notes.join("; "));
    }
    return result;
}

Merger::Merger(const Database* sourceDb, Database* targetDb)
    : m_mode(Group::Default)
{
    if (!sourceDb || !targetDb) {
        Q_ASSERT(sourceDb && targetDb);
        return;
    }

    m_context = MergeContext{
        sourceDb, targetDb, sourceDb->rootGroup(), targetDb->rootGroup(), sourceDb->rootGroup(), targetDb->rootGroup()};
}

Merger::Merger(const Group* sourceGroup, Group* targetGroup)
    : m_mode(Group::Default)
{
    if (!sourceGroup || !targetGroup) {
        Q_ASSERT(sourceGroup && targetGroup);
        return;
    }

    m_context = MergeContext{sourceGroup->database(),
                             targetGroup->database(),
                             sourceGroup->database()->rootGroup(),
                             targetGroup->database()->rootGroup(),
                             sourceGroup,
                             targetGroup};
}

void Merger::setForcedMergeMode(Group::MergeMode mode)
{
    m_mode = mode;
}

void Merger::resetForcedMergeMode()
{
    m_mode = Group::Default;
}

void Merger::setSkipDatabaseCustomData(bool state)
{
    m_skipCustomData = state;
}

Merger::ChangeList Merger::merge(bool dryRun)
{
    m_dryRun = dryRun;
    recordOriginalPaths();
    const auto mode = m_mode == Group::Default ? m_context.m_targetGroup->mergeMode() : m_mode;
    m_selectDeletions = m_selectionActive && mode == Group::Synchronize;
    m_targetDeletionTimes.clear();
    m_deletedInTarget.clear();
    if (m_selectDeletions) {
        for (const auto& object : m_context.m_targetDb->deletedObjects()) {
            m_targetDeletionTimes.insert(object.uuid, object.deletionTime);
        }
    }
    // Order of merge steps is important - it is possible that we
    // create some items before deleting them afterwards
    ChangeList changes;
    changes << mergeGroup(m_context);
    changes << (m_selectDeletions ? mergeSelectedDeletions(m_context) : mergeDeletions(m_context));
    changes << mergeMetadata(m_context);

    // At this point we have a list of changes we may want to show the user
    if (!changes.isEmpty() && !dryRun) {
        m_context.m_targetDb->markAsModified();
    }
    m_dryRun = false;
    return changes;
}

Merger::ChangeList Merger::mergeGroup(const MergeContext& context)
{
    ChangeList changes;
    // merge entries
    const QList<Entry*> sourceEntries = context.m_sourceGroup->entries();
    for (Entry* sourceEntry : sourceEntries) {
        Entry* targetEntry = context.m_targetRootGroup->findEntryByUuid(sourceEntry->uuid());
        if (!targetEntry) {
            // This entry does not exist at all. Create it.
            changes << Change(Change::Type::Added, *sourceEntry)
                           .setTimes({}, sourceEntry->timeInfo().lastModificationTime())
                           .setDecidedBy(Change::DecidedBy::NotInTarget);
            if (m_targetDeletionTimes.contains(sourceEntry->uuid())) {
                // Deleted in yours: it only comes back when ticked
                changes.last()
                    .setOutcome(Change::Outcome::DeletedInTarget)
                    .setTimes(m_targetDeletionTimes.value(sourceEntry->uuid()),
                              sourceEntry->timeInfo().lastModificationTime())
                    .setDecidedBy(Change::DecidedBy::DeletionTime);
                m_deletedInTarget.insert(sourceEntry->uuid(), false);
            }
            if (!m_dryRun && isTicked(changes.last())) {
                targetEntry = sourceEntry->clone(Entry::CloneIncludeHistory);
                moveEntry(targetEntry, context.m_targetGroup);
            }
        } else {
            // Entry is already present in the database. Update it.
            const bool locationChanged =
                targetEntry->timeInfo().locationChanged() < sourceEntry->timeInfo().locationChanged();
            if (locationChanged && targetEntry->group() != context.m_targetGroup) {
                changes << Change(Change::Type::Moved,
                                  *targetEntry,
                                  tr("Previous location: %1").arg(targetEntry->group()->name()))
                               .setGroup(originalPath(targetEntry))
                               .setTimes(targetEntry->timeInfo().lastModificationTime(),
                                         sourceEntry->timeInfo().lastModificationTime())
                               .setDecidedBy(Change::DecidedBy::LocationChanged);
                if (!m_dryRun && isTicked(changes.last())) {
                    moveEntry(targetEntry, context.m_targetGroup);
                }
            }
            // Report the entry where it is now, in the preview as in the real merge, where it may already
            // be moved; an entry that is moved and changed has its rows in the same group
            const auto currentGroup = originalPath(targetEntry);
            for (auto& change : resolveEntryConflict(context, sourceEntry, targetEntry)) {
                changes << change.setGroup(currentGroup);
            }
        }
    }

    // merge child groups recursively
    const QList<Group*> sourceChildGroups = context.m_sourceGroup->children();
    for (Group* sourceChildGroup : sourceChildGroups) {
        bool groupCreated = false;
        // An unticked new group isn't created; its contents are merged like a preview, so their rows
        // are still reported, but nothing is added
        bool skipGroup = false;
        Group* targetChildGroup = context.m_targetRootGroup->findGroupByUuid(sourceChildGroup->uuid());
        if (!targetChildGroup) {
            changes
                << Change(Change::Type::Added,
                          *sourceChildGroup,
                          tr("Number of entries in group: %1").arg(QString::number(sourceChildGroup->entries().size())))
                       .setTimes({}, sourceChildGroup->timeInfo().lastModificationTime())
                       .setDecidedBy(Change::DecidedBy::NotInTarget);
            if (m_targetDeletionTimes.contains(sourceChildGroup->uuid())) {
                // Deleted in yours: it only comes back when ticked
                changes.last()
                    .setOutcome(Change::Outcome::DeletedInTarget)
                    .setTimes(m_targetDeletionTimes.value(sourceChildGroup->uuid()),
                              sourceChildGroup->timeInfo().lastModificationTime())
                    .setDecidedBy(Change::DecidedBy::DeletionTime);
                m_deletedInTarget.insert(sourceChildGroup->uuid(), true);
            }
            skipGroup = !isTicked(changes.last());
            // Create the target group, it will be cleaned up later if in dry run mode
            targetChildGroup = sourceChildGroup->clone(Entry::CloneNoFlags, Group::CloneNoFlags);
            groupCreated = true;
            if (!m_dryRun && !skipGroup) {
                moveGroup(targetChildGroup, context.m_targetGroup);
                TimeInfo timeinfo = targetChildGroup->timeInfo();
                timeinfo.setLocationChanged(sourceChildGroup->timeInfo().locationChanged());
                targetChildGroup->setTimeInfo(timeinfo);
            }
        } else {
            bool locationChanged =
                targetChildGroup->timeInfo().locationChanged() < sourceChildGroup->timeInfo().locationChanged();
            if (locationChanged && targetChildGroup->parent() != context.m_targetGroup) {
                changes << Change(Change::Type::Moved,
                                  *targetChildGroup,
                                  tr("Previous location: %1").arg(targetChildGroup->parentGroup()->name()))
                               .setGroup(originalPath(targetChildGroup))
                               .setTimes(targetChildGroup->timeInfo().lastModificationTime(),
                                         sourceChildGroup->timeInfo().lastModificationTime())
                               .setDecidedBy(Change::DecidedBy::LocationChanged);
                if (!m_dryRun && isTicked(changes.last())) {
                    moveGroup(targetChildGroup, context.m_targetGroup);
                    TimeInfo timeinfo = targetChildGroup->timeInfo();
                    timeinfo.setLocationChanged(sourceChildGroup->timeInfo().locationChanged());
                    targetChildGroup->setTimeInfo(timeinfo);
                }
            }
            changes << resolveGroupConflict(context, sourceChildGroup, targetChildGroup);
        }
        MergeContext subcontext{context.m_sourceDb,
                                context.m_targetDb,
                                context.m_sourceRootGroup,
                                context.m_targetRootGroup,
                                sourceChildGroup,
                                targetChildGroup};
        {
            SkipScope skip(this, skipGroup);
            changes << mergeGroup(subcontext);
            // Cleanup the temporary target group structure
            if (m_dryRun && groupCreated) {
                delete subcontext.m_targetGroup;
            }
        }
    }
    return changes;
}

Merger::ChangeList
Merger::resolveGroupConflict(const MergeContext& context, const Group* sourceChildGroup, Group* targetChildGroup)
{
    Q_UNUSED(context);
    ChangeList changes;

    const QDateTime timeExisting = targetChildGroup->timeInfo().lastModificationTime();
    const QDateTime timeOther = sourceChildGroup->timeInfo().lastModificationTime();

    // Same time, different settings: yours is kept and the incoming settings are dropped. Show it as a
    // conflict, like entries, instead of dropping them silently. A ticked conflict takes the incoming settings
    bool conflictTicked = false;
    if (timeExisting == timeOther) {
        QStringList differences;
        if (targetChildGroup->name() != sourceChildGroup->name()) {
            differences << tr("Group name");
        }
        if (targetChildGroup->notes() != sourceChildGroup->notes()) {
            differences << tr("Notes");
        }
        if (targetChildGroup->iconNumber() != sourceChildGroup->iconNumber()
            || targetChildGroup->iconUuid() != sourceChildGroup->iconUuid()) {
            differences << tr("Icon");
        }
        if (targetChildGroup->timeInfo().expiryTime() != sourceChildGroup->timeInfo().expiryTime()) {
            differences << tr("Expiry time");
        }
        if (!differences.isEmpty()) {
            changes << Change(Change::Type::Modified, *targetChildGroup, differences.join(", "))
                           .setGroup(originalPath(targetChildGroup))
                           .setOutcome(Change::Outcome::SameTimestampConflict)
                           .setTimes(timeExisting, timeOther)
                           .setDecidedBy(Change::DecidedBy::ModificationTime);
            conflictTicked = isTicked(changes.last());
        }
        if (!conflictTicked) {
            return changes;
        }
    }

    // only if the other group is newer (or a ticked conflict), update the existing one.
    if (timeExisting < timeOther || conflictTicked) {
        // An unticked row: report it, change nothing
        SkipScope skip(this,
                       !conflictTicked && !isTicked({targetChildGroup->uuid(), Change::Type::Modified, true}, true));
        QStringList modifications;
        auto updateIfNecessary = [&modifications, this](const auto& targetValue,
                                                        const auto& sourceValue,
                                                        auto&& updateFunction,
                                                        const QString& modification) {
            if (targetValue != sourceValue) {
                modifications << modification;
                if (!m_dryRun) {
                    updateFunction(sourceValue);
                }
                return true;
            }
            return false;
        };
        updateIfNecessary(
            targetChildGroup->name(),
            sourceChildGroup->name(),
            [&](auto&& newValue) { targetChildGroup->setName(newValue); },
            tr("Group name"));
        updateIfNecessary(
            targetChildGroup->notes(),
            sourceChildGroup->notes(),
            [&](auto&& newValue) { targetChildGroup->setNotes(newValue); },
            tr("Notes"));
        if (sourceChildGroup->iconNumber() == 0) {
            updateIfNecessary(
                targetChildGroup->iconUuid(),
                sourceChildGroup->iconUuid(),
                [&](auto&& newValue) { targetChildGroup->setIcon(newValue); },
                tr("Icon (UUID)"));
        } else {
            updateIfNecessary(
                targetChildGroup->iconNumber(),
                sourceChildGroup->iconNumber(),
                [&](auto&& newValue) { targetChildGroup->setIcon(newValue); },
                tr("Icon (Number)"));
        }
        updateIfNecessary(
            targetChildGroup->timeInfo().expiryTime(),
            sourceChildGroup->timeInfo().expiryTime(),
            [&](auto&& newValue) { targetChildGroup->setExpiryTime(newValue); },
            tr("Expiry time"));
        updateIfNecessary(
            timeExisting,
            timeOther,
            [&](auto&& newValue) {
                TimeInfo timeInfo = targetChildGroup->timeInfo();
                timeInfo.setLastModificationTime(newValue);
                targetChildGroup->setTimeInfo(timeInfo);
            },
            tr("Modification time"));
        if (conflictTicked) {
            return changes;
        }
        changes << Change(Change::Type::Modified, *targetChildGroup, modifications.join(", "))
                       .setGroup(originalPath(targetChildGroup))
                       .setTimes(timeExisting, timeOther)
                       .setDecidedBy(Change::DecidedBy::ModificationTime);
    }
    return changes;
}

void Merger::moveEntry(Entry* entry, Group* targetGroup)
{
    if (m_dryRun) {
        return;
    }

    Q_ASSERT(entry);
    Group* sourceGroup = entry->group();
    if (sourceGroup == targetGroup) {
        return;
    }
    const bool sourceGroupUpdateTimeInfo = sourceGroup ? sourceGroup->canUpdateTimeinfo() : false;
    if (sourceGroup) {
        sourceGroup->setUpdateTimeinfo(false);
    }
    const bool targetGroupUpdateTimeInfo = targetGroup ? targetGroup->canUpdateTimeinfo() : false;
    if (targetGroup) {
        targetGroup->setUpdateTimeinfo(false);
    }
    const bool entryUpdateTimeInfo = entry->canUpdateTimeinfo();
    entry->setUpdateTimeinfo(false);

    entry->setGroup(targetGroup);

    entry->setUpdateTimeinfo(entryUpdateTimeInfo);
    if (targetGroup) {
        targetGroup->setUpdateTimeinfo(targetGroupUpdateTimeInfo);
    }
    if (sourceGroup) {
        sourceGroup->setUpdateTimeinfo(sourceGroupUpdateTimeInfo);
    }
}

void Merger::moveGroup(Group* group, Group* targetGroup)
{
    if (m_dryRun) {
        return;
    }

    Q_ASSERT(group);
    Group* sourceGroup = group->parentGroup();
    if (sourceGroup == targetGroup) {
        return;
    }
    const bool sourceGroupUpdateTimeInfo = sourceGroup ? sourceGroup->canUpdateTimeinfo() : false;
    if (sourceGroup) {
        sourceGroup->setUpdateTimeinfo(false);
    }
    const bool targetGroupUpdateTimeInfo = targetGroup ? targetGroup->canUpdateTimeinfo() : false;
    if (targetGroup) {
        targetGroup->setUpdateTimeinfo(false);
    }
    const bool groupUpdateTimeInfo = group->canUpdateTimeinfo();
    group->setUpdateTimeinfo(false);

    group->setParent(targetGroup);

    group->setUpdateTimeinfo(groupUpdateTimeInfo);
    if (targetGroup) {
        targetGroup->setUpdateTimeinfo(targetGroupUpdateTimeInfo);
    }
    if (sourceGroup) {
        sourceGroup->setUpdateTimeinfo(sourceGroupUpdateTimeInfo);
    }
}

void Merger::eraseEntry(Entry* entry)
{
    if (m_dryRun) {
        return;
    }

    Database* database = entry->database();
    // most simple method to remove an item from DeletedObjects :(
    const QList<DeletedObject> deletions = database->deletedObjects();
    Group* parentGroup = entry->group();
    const bool groupUpdateTimeInfo = parentGroup ? parentGroup->canUpdateTimeinfo() : false;
    if (parentGroup) {
        parentGroup->setUpdateTimeinfo(false);
    }
    delete entry;
    if (parentGroup) {
        parentGroup->setUpdateTimeinfo(groupUpdateTimeInfo);
    }
    database->setDeletedObjects(deletions);
}

void Merger::eraseGroup(Group* group)
{
    if (m_dryRun) {
        return;
    }

    Database* database = group->database();
    // most simple method to remove an item from DeletedObjects :(
    const QList<DeletedObject> deletions = database->deletedObjects();
    Group* parentGroup = group->parentGroup();
    const bool groupUpdateTimeInfo = parentGroup ? parentGroup->canUpdateTimeinfo() : false;
    if (parentGroup) {
        parentGroup->setUpdateTimeinfo(false);
    }
    delete group;
    if (parentGroup) {
        parentGroup->setUpdateTimeinfo(groupUpdateTimeInfo);
    }
    database->setDeletedObjects(deletions);
}

Merger::ChangeList Merger::resolveEntryConflict_MergeHistories(const MergeContext& context,
                                                               const Entry* sourceEntry,
                                                               Entry* targetEntry,
                                                               Group::MergeMode mergeMethod)
{
    Q_UNUSED(context);

    ChangeList changes;
    const int comparison = compare(targetEntry->timeInfo().lastModificationTime(),
                                   sourceEntry->timeInfo().lastModificationTime(),
                                   CompareItemIgnoreMilliseconds);
    // The outcome already says whether history is added, so Details lists only the changed fields
    const auto differences = targetEntry->calculateDifference(sourceEntry);
    const int maxItems = targetEntry->database()->metadata()->historyMaxItems();
    // Last access time and usage count change when an entry is only opened or copied, so they
    // don't count as conflicting contents
    const bool sameContents = comparison != 0
                              || targetEntry->equals(sourceEntry,
                                                     CompareItemIgnoreMilliseconds | CompareItemIgnoreHistory
                                                         | CompareItemIgnoreLocation | CompareItemIgnoreStatistics);
    if (comparison < 0) {
        qDebug("Merge %s/%s with alien on top under %s",
               qPrintable(targetEntry->title()),
               qPrintable(sourceEntry->title()),
               qPrintable(targetEntry->group()->name()));
        changes << Change(Change::Type::Modified,
                          *targetEntry,
                          Change::Outcome::IncomingReplacesCurrent,
                          differences.join(", "))
                       .setTimes(targetEntry->timeInfo().lastModificationTime(),
                                 sourceEntry->timeInfo().lastModificationTime())
                       .setDecidedBy(Change::DecidedBy::ModificationTime);
        if (isTicked(changes.last())) {
            takeIncoming(sourceEntry, targetEntry, mergeMethod, maxItems, false);
        }
    } else {
        qDebug("Merge %s/%s with local on top/under %s",
               qPrintable(targetEntry->title()),
               qPrintable(sourceEntry->title()),
               qPrintable(targetEntry->group()->name()));
        // Work out the row first, like a preview; then make the change if the row is ticked
        DroppedHistory dropped;
        bool changed;
        {
            // Quiet: the conflict warnings are logged once, when the change is made below
            SkipScope preview(this, true);
            const QScopedValueRollback quiet(m_quiet, true);
            changed = mergeHistory(sourceEntry, targetEntry, mergeMethod, maxItems, &dropped);
        }
        if (changed || !sameContents) {
            auto outcome = Change::Outcome::IncomingAddedToHistory;
            if (comparison == 0) {
                // Same contents: only older versions are added. Different contents: a conflict, shown even
                // when the history doesn't change (yours is kept and the incoming version is dropped)
                outcome = sameContents ? Change::Outcome::IncomingHistoryOnly : Change::Outcome::SameTimestampConflict;
            }
            // History-only rows are decided by the older versions; the others by the modification times
            const auto decidedBy = outcome == Change::Outcome::IncomingHistoryOnly
                                       ? Change::DecidedBy::History
                                       : Change::DecidedBy::ModificationTime;
            changes << Change(Change::Type::Modified, *targetEntry, outcome, differences.join(", "))
                           .setTimes(targetEntry->timeInfo().lastModificationTime(),
                                     sourceEntry->timeInfo().lastModificationTime())
                           .setDecidedBy(decidedBy)
                           .setDroppedHistory(dropped.target, dropped.source);
            const bool ticked = isTicked(changes.last());
            if (outcome == Change::Outcome::SameTimestampConflict) {
                if (ticked) {
                    // Take the incoming version; yours has the same time, so add it to the history explicitly
                    takeIncoming(sourceEntry, targetEntry, mergeMethod, maxItems, true);
                } else {
                    // Yours kept; older incoming versions are still added, as before
                    mergeHistory(sourceEntry, targetEntry, mergeMethod, maxItems);
                }
            } else if (ticked) {
                mergeHistory(sourceEntry, targetEntry, mergeMethod, maxItems);
            }
        }
    }
    return changes;
}

void Merger::takeIncoming(const Entry* sourceEntry,
                          Entry* targetEntry,
                          Group::MergeMode mergeMethod,
                          int maxItems,
                          bool keepYoursInHistory)
{
    if (m_dryRun) {
        return;
    }
    Group* currentGroup = targetEntry->group();
    Entry* clonedEntry = sourceEntry->clone(Entry::CloneIncludeHistory);
    mergeHistory(targetEntry, clonedEntry, mergeMethod, maxItems);
    if (keepYoursInHistory) {
        const bool updateTimeInfo = clonedEntry->canUpdateTimeinfo();
        clonedEntry->setUpdateTimeinfo(false);
        clonedEntry->addHistoryItem(targetEntry->clone(Entry::CloneNoFlags));
        clonedEntry->truncateHistory();
        clonedEntry->setUpdateTimeinfo(updateTimeInfo);
    }
    eraseEntry(targetEntry);
    moveEntry(clonedEntry, currentGroup);
}

Merger::ChangeList
Merger::resolveEntryConflict(const MergeContext& context, const Entry* sourceEntry, Entry* targetEntry)
{
    // We need to cut off the milliseconds since the persistent format only supports times down to seconds
    // so when we import data from a remote source, it may represent the (or even some msec newer) data
    // which may be discarded due to higher runtime precision
    Group::MergeMode mergeMode = m_mode;
    if (mergeMode == Group::Default && context.m_targetGroup) {
        mergeMode = context.m_targetGroup->mergeMode();
    }
    return resolveEntryConflict_MergeHistories(context, sourceEntry, targetEntry, mergeMode);
}

namespace
{
    // The versions Entry::truncateHistory() would remove from a history (oldest first), without removing them
    QSet<const Entry*> droppedByHistoryLimits(const QList<Entry*>& history, int maxItems, int maxSize)
    {
        QSet<const Entry*> dropped;
        QList<const Entry*> kept;
        int count = 0;
        for (auto it = history.crbegin(); it != history.crend(); ++it) {
            if (maxItems > -1 && ++count > maxItems) {
                dropped.insert(*it);
            } else {
                kept.prepend(*it);
            }
        }
        if (maxSize > -1) {
            int size = 0;
            for (auto it = kept.crbegin(); it != kept.crend(); ++it) {
                if (size <= maxSize) {
                    size += (*it)->size();
                }
                if (size > maxSize) {
                    dropped.insert(*it);
                }
            }
        }
        return dropped;
    }
} // namespace

bool Merger::mergeHistory(const Entry* sourceEntry,
                          Entry* targetEntry,
                          Group::MergeMode mergeMethod,
                          const int maxItems,
                          DroppedHistory* dropped)
{
    Q_UNUSED(mergeMethod);
    // Last access time and usage count change whenever an entry is opened or copied, so versions that
    // differ only in those count as the same version
    constexpr CompareItemOptions IgnoreForHistory = CompareItemIgnoreMilliseconds | CompareItemIgnoreStatistics;
    const auto targetHistoryItems = targetEntry->historyItems();
    const auto sourceHistoryItems = sourceEntry->historyItems();
    const int comparison = compare(sourceEntry->timeInfo().lastModificationTime(),
                                   targetEntry->timeInfo().lastModificationTime(),
                                   CompareItemIgnoreMilliseconds);
    const bool preferLocal = comparison < 0;
    const bool preferRemote = comparison > 0;

    QMap<QDateTime, Entry*> merged;
    for (Entry* historyItem : targetHistoryItems) {
        const QDateTime modificationTime = Clock::serialized(historyItem->timeInfo().lastModificationTime());
        if (!m_quiet && merged.contains(modificationTime)
            && !merged[modificationTime]->equals(historyItem, IgnoreForHistory)) {
            qWarning("Inconsistent history entry of %s[%s] at %s contains conflicting changes - conflict resolution "
                     "may lose data!",
                     qPrintable(sourceEntry->title()),
                     qPrintable(sourceEntry->uuidToHex()),
                     qPrintable(modificationTime.toString("yyyy-MM-dd HH-mm-ss-zzz")));
        }
        merged[modificationTime] = historyItem->clone(Entry::CloneNoFlags);
    }
    for (Entry* historyItem : sourceHistoryItems) {
        // Items with same modification-time changes will be regarded as same (like KeePass2)
        const QDateTime modificationTime = Clock::serialized(historyItem->timeInfo().lastModificationTime());
        if (!m_quiet && merged.contains(modificationTime)
            && !merged[modificationTime]->equals(historyItem, IgnoreForHistory)) {
            qWarning("History entry of %s[%s] at %s contains conflicting changes - conflict resolution may lose data!",
                     qPrintable(sourceEntry->title()),
                     qPrintable(sourceEntry->uuidToHex()),
                     qPrintable(modificationTime.toString("yyyy-MM-dd HH-mm-ss-zzz")));
        }
        if (preferRemote && merged.contains(modificationTime)) {
            // forcefully apply the remote history item
            delete merged.take(modificationTime);
        }
        if (!merged.contains(modificationTime)) {
            merged[modificationTime] = historyItem->clone(Entry::CloneNoFlags);
        }
    }

    const QDateTime targetModificationTime = Clock::serialized(targetEntry->timeInfo().lastModificationTime());
    const QDateTime sourceModificationTime = Clock::serialized(sourceEntry->timeInfo().lastModificationTime());
    if (!m_quiet && targetModificationTime == sourceModificationTime
        && !targetEntry->equals(sourceEntry, IgnoreForHistory | CompareItemIgnoreHistory | CompareItemIgnoreLocation)) {
        qWarning("Entry of %s[%s] contains conflicting changes - conflict resolution may lose data!",
                 qPrintable(sourceEntry->title()),
                 qPrintable(sourceEntry->uuidToHex()));
    }

    if (targetModificationTime < sourceModificationTime) {
        if (preferLocal && merged.contains(targetModificationTime)) {
            // forcefully apply the local history item
            delete merged.take(targetModificationTime);
        }
        if (!merged.contains(targetModificationTime)) {
            merged[targetModificationTime] = targetEntry->clone(Entry::CloneNoFlags);
        }
    } else if (targetModificationTime > sourceModificationTime) {
        if (preferRemote && !merged.contains(sourceModificationTime)) {
            // forcefully apply the remote history item
            delete merged.take(sourceModificationTime);
        }
        if (!merged.contains(sourceModificationTime)) {
            merged[sourceModificationTime] = sourceEntry->clone(Entry::CloneNoFlags);
        }
    }

    bool changed = false;
    const auto updatedHistoryItems = merged.values();
    for (int i = 0; i < maxItems; ++i) {
        const Entry* oldEntry = targetHistoryItems.value(targetHistoryItems.count() - i);
        const Entry* newEntry = updatedHistoryItems.value(updatedHistoryItems.count() - i);
        if (!oldEntry && !newEntry) {
            continue;
        }
        if (oldEntry && newEntry && oldEntry->equals(newEntry, IgnoreForHistory)) {
            continue;
        }
        changed = true;
        break;
    }
    if (!changed) {
        qDeleteAll(updatedHistoryItems);
        return false;
    }
    // Predict what the history limits will drop (the same in a dry run). Versions the current history
    // would lose anyway, e.g. after the limits were lowered, aren't caused by the merge and don't count
    if (dropped && targetEntry->database()) {
        const auto* metadata = targetEntry->database()->metadata();
        const auto droppedNow =
            droppedByHistoryLimits(updatedHistoryItems, metadata->historyMaxItems(), metadata->historyMaxSize());
        const auto droppedAnyway =
            droppedByHistoryLimits(targetHistoryItems, metadata->historyMaxItems(), metadata->historyMaxSize());
        QSet<QDateTime> targetTimes;
        QSet<QDateTime> droppedAnywayTimes;
        for (const Entry* item : targetHistoryItems) {
            const auto time = Clock::serialized(item->timeInfo().lastModificationTime());
            targetTimes.insert(time);
            if (droppedAnyway.contains(item)) {
                droppedAnywayTimes.insert(time);
            }
        }
        for (const Entry* item : droppedNow) {
            const auto time = Clock::serialized(item->timeInfo().lastModificationTime());
            if (!targetTimes.contains(time)) {
                ++dropped->source;
            } else if (!droppedAnywayTimes.contains(time)) {
                ++dropped->target;
            }
        }
    }
    if (!m_dryRun) {
        // We need to prevent any modification to the database since every change should be tracked either
        // in a clone history item or in the Entry itself
        const TimeInfo timeInfo = targetEntry->timeInfo();
        const bool blockedSignals = targetEntry->blockSignals(true);
        bool updateTimeInfo = targetEntry->canUpdateTimeinfo();
        targetEntry->setUpdateTimeinfo(false);
        targetEntry->removeHistoryItems(targetHistoryItems);
        for (Entry* historyItem : merged) {
            Q_ASSERT(!historyItem->parent());
            targetEntry->addHistoryItem(historyItem);
        }
        targetEntry->truncateHistory();
        targetEntry->blockSignals(blockedSignals);
        targetEntry->setUpdateTimeinfo(updateTimeInfo);
        Q_ASSERT(timeInfo == targetEntry->timeInfo());
        Q_UNUSED(timeInfo);
    }
    return true;
}

Merger::ChangeList Merger::mergeDeletions(const MergeContext& context)
{
    ChangeList changes;
    Group::MergeMode mergeMode = m_mode == Group::Default ? context.m_targetGroup->mergeMode() : m_mode;
    if (mergeMode != Group::Synchronize) {
        // no deletions are applied for any other strategy!
        return changes;
    }

    const auto targetDeletions = context.m_targetDb->deletedObjects();
    const auto sourceDeletions = context.m_sourceDb->deletedObjects();

    QList<DeletedObject> deletions;
    QMap<QUuid, DeletedObject> mergedDeletions;
    QList<Entry*> entries;
    QList<Group*> groups;

    for (const auto& object : (targetDeletions + sourceDeletions)) {
        if (!mergedDeletions.contains(object.uuid)) {
            mergedDeletions[object.uuid] = object;
            auto* entry = context.m_targetRootGroup->findEntryByUuid(object.uuid);
            if (entry) {
                entries << entry;
                continue;
            }
            auto* group = context.m_targetRootGroup->findGroupByUuid(object.uuid);
            if (group) {
                groups << group;
                continue;
            }
            deletions << object;
            continue;
        }
        if (mergedDeletions[object.uuid].deletionTime > object.deletionTime) {
            mergedDeletions[object.uuid] = object;
        }
    }

    while (!entries.isEmpty()) {
        auto* entry = entries.takeFirst();
        const auto& object = mergedDeletions[entry->uuid()];
        if (entry->timeInfo().lastModificationTime() > object.deletionTime) {
            // keep deleted entry since it was changed after deletion date
            continue;
        }
        deletions << object;
        if (entry->group()) {
            changes << Change(Change::Type::Deleted, *entry, tr("Explicit deletion"))
                           .setGroup(originalPath(entry))
                           .setTimes(entry->timeInfo().lastModificationTime(), object.deletionTime)
                           .setDecidedBy(Change::DecidedBy::DeletionTime);
        } else {
            changes << Change(Change::Type::Deleted, *entry, tr("Implicit deletion (e.g. removal of parent group)"))
                           .setGroup(originalPath(entry))
                           .setTimes(entry->timeInfo().lastModificationTime(), object.deletionTime)
                           .setDecidedBy(Change::DecidedBy::ParentDeleted);
        }
        if (!m_dryRun) {
            eraseEntry(entry);
        }
    }

    while (!groups.isEmpty()) {
        auto* group = groups.takeFirst();
        if (Tools::asSet(group->children()).intersects(Tools::asSet(groups))) {
            // we need to finish all children before we are able to determine if the group can be removed
            groups << group;
            continue;
        }
        const auto& object = mergedDeletions[group->uuid()];
        if (group->timeInfo().lastModificationTime() > object.deletionTime) {
            // keep deleted group since it was changed after deletion date
            continue;
        }
        if (!group->entriesRecursive(false).isEmpty() || !group->groupsRecursive(false).isEmpty()) {
            // keep deleted group since it contains undeleted content
            continue;
        }
        deletions << object;
        if (group->parentGroup()) {
            changes << Change(Change::Type::Deleted, *group, tr("Explicit deletion"))
                           .setGroup(originalPath(group))
                           .setTimes(group->timeInfo().lastModificationTime(), object.deletionTime)
                           .setDecidedBy(Change::DecidedBy::DeletionTime);
        } else {
            changes << Change(Change::Type::Deleted, *group, tr("Implicit deletion (e.g. removal of parent group)"))
                           .setGroup(originalPath(group))
                           .setTimes(group->timeInfo().lastModificationTime(), object.deletionTime)
                           .setDecidedBy(Change::DecidedBy::ParentDeleted);
        }
        if (!m_dryRun) {
            eraseGroup(group);
        }
    }
    // Put every deletion to the earliest date of deletion
    if (deletions != context.m_targetDb->deletedObjects()) {
        changes << Change(Change::Type::Metadata, deletedObjectsDetails());
        if (!m_dryRun) {
            context.m_targetDb->setDeletedObjects(deletions);
        }
    }

    return changes;
}

Merger::ChangeList Merger::mergeSelectedDeletions(const MergeContext& context)
{
    // Like mergeDeletions, with the merge window's rules. Every deletion is a row whatever is ticked, so a
    // real merge reports the same rows as its preview; a deletion is made (and recorded) only when ticked
    ChangeList changes;
    QHash<QUuid, DeletedObject> merged;
    QList<QUuid> order;
    for (const auto& object : context.m_targetDb->deletedObjects() + context.m_sourceDb->deletedObjects()) {
        if (!merged.contains(object.uuid)) {
            merged.insert(object.uuid, object);
            order << object.uuid;
        } else if (merged[object.uuid].deletionTime > object.deletionTime) {
            // Every deletion gets the earliest date
            merged[object.uuid] = object;
        }
    }

    // The deletion records after the merge, and as they would be with every row ticked (that decides the
    // "Changed deleted objects" row, so it doesn't depend on the ticks)
    QList<DeletedObject> records;
    QSet<QUuid> allTickedRecords;
    QList<Entry*> entries;
    QList<Group*> groups;
    for (const auto& uuid : order) {
        const auto& object = merged[uuid];
        if (m_deletedInTarget.contains(uuid)) {
            // Deleted in yours, still in incoming: its "Added" row decides. Ticked, it came back, so the
            // deletion record goes; unticked, it stays deleted
            if (!isTicked({uuid, Change::Type::Added, m_deletedInTarget.value(uuid)}, true)) {
                records << object;
            }
            continue;
        }
        if (auto* entry = context.m_targetRootGroup->findEntryByUuid(uuid)) {
            entries << entry;
        } else if (auto* group = context.m_targetRootGroup->findGroupByUuid(uuid)) {
            groups << group;
        } else {
            records << object;
            allTickedRecords.insert(uuid);
        }
    }

    // Items with a deletion row; a group gets one only when everything inside it has one
    QSet<QUuid> withRow;
    auto deletionRow = [&](Change change, const TimeInfo& timeInfo, const DeletedObject& object) {
        change.setTimes(timeInfo.lastModificationTime(), object.deletionTime)
            .setDecidedBy(Change::DecidedBy::DeletionTime);
        if (timeInfo.lastModificationTime() > object.deletionTime) {
            // Changed in yours after the deletion: kept unless ticked
            change.setOutcome(Change::Outcome::TargetNewerThanDeletion);
        }
        changes << change;
        withRow.insert(object.uuid);
        allTickedRecords.insert(object.uuid);
        return isTicked(change);
    };

    for (auto* entry : asConst(entries)) {
        const auto& object = merged[entry->uuid()];
        const auto change =
            Change(Change::Type::Deleted, *entry, tr("Explicit deletion")).setGroup(originalPath(entry));
        if (deletionRow(change, entry->timeInfo(), object)) {
            records << object;
            if (!m_dryRun) {
                eraseEntry(entry);
            }
        }
    }

    // Groups inside other groups first: a group can only go once everything inside it has gone
    auto depth = [](const Group* group) {
        int levels = 0;
        for (auto* parent = group->parentGroup(); parent; parent = parent->parentGroup()) {
            ++levels;
        }
        return levels;
    };
    std::stable_sort(groups.begin(), groups.end(), [&](const Group* a, const Group* b) { return depth(a) > depth(b); });
    for (auto* group : asConst(groups)) {
        const auto& object = merged[group->uuid()];
        // Decided by the rows, not by what is left, so the preview (where nothing is deleted) and the real
        // merge (where the ticked contents are already gone) agree
        const auto entriesInside = group->entriesRecursive(false);
        const auto groupsInside = group->groupsRecursive(false);
        const bool allInsideHaveRows =
            std::all_of(entriesInside.cbegin(),
                        entriesInside.cend(),
                        [&](const Entry* entry) { return withRow.contains(entry->uuid()); })
            && std::all_of(groupsInside.cbegin(), groupsInside.cend(), [&](const Group* inside) {
                   return withRow.contains(inside->uuid());
               });
        if (!allInsideHaveRows) {
            // Something inside it stays, so the group stays too (as in mergeDeletions)
            continue;
        }
        const auto change =
            Change(Change::Type::Deleted, *group, tr("Explicit deletion")).setGroup(originalPath(group));
        // A ticked group only goes once it's empty: the merge window ticks everything inside it too
        if (deletionRow(change, group->timeInfo(), object)
            && (m_dryRun || (entriesInside.isEmpty() && groupsInside.isEmpty()))) {
            records << object;
            if (!m_dryRun) {
                eraseGroup(group);
            }
        }
    }

    QSet<QUuid> currentRecords;
    for (const auto& object : context.m_targetDb->deletedObjects()) {
        currentRecords.insert(object.uuid);
    }
    if (allTickedRecords != currentRecords) {
        changes << Change(Change::Type::Metadata, deletedObjectsDetails());
    }
    if (!m_dryRun && records != context.m_targetDb->deletedObjects()) {
        context.m_targetDb->setDeletedObjects(records);
    }
    return changes;
}

QString Merger::deletedObjectsDetails()
{
    return tr("Changed deleted objects");
}

Merger::ChangeList Merger::mergeMetadata(const MergeContext& context)
{
    // TODO HNH: missing handling of recycle bin, names, templates for groups and entries,
    //           public data (entries of newer dict override keys of older dict - ignoring
    //           their own age - it is enough if one entry of the whole dict is newer) => possible lost update
    ChangeList changes;
    auto* sourceMetadata = context.m_sourceDb->metadata();
    auto* targetMetadata = context.m_targetDb->metadata();

    for (const auto& iconUuid : sourceMetadata->customIconsOrder()) {
        if (!targetMetadata->hasCustomIcon(iconUuid)) {
            changes << Change(Change::Type::Metadata,
                              tr("Adding new icon %1").arg(QString::fromLatin1(iconUuid.toRfc4122().toHex())));
            if (!m_dryRun) {
                targetMetadata->addCustomIcon(iconUuid, sourceMetadata->customIcon(iconUuid));
            }
        }
    }

    // Some merges shouldn't modify the database custom data
    if (m_skipCustomData) {
        return changes;
    }

    // Merge Custom Data if source is newer
    const auto targetCustomDataModificationTime = targetMetadata->customData()->lastModified();
    const auto sourceCustomDataModificationTime = sourceMetadata->customData()->lastModified();
    if (!targetMetadata->customData()->contains(CustomData::LastModified)
        || (targetCustomDataModificationTime.isValid() && sourceCustomDataModificationTime.isValid()
            && targetCustomDataModificationTime < sourceCustomDataModificationTime)) {
        const auto sourceCustomDataKeys = sourceMetadata->customData()->keys();
        const auto targetCustomDataKeys = targetMetadata->customData()->keys();

        // Check missing keys from source. Remove those from target
        for (const auto& key : targetCustomDataKeys) {
            // Do not remove protected custom data
            if (!sourceMetadata->customData()->contains(key) && !sourceMetadata->customData()->isProtected(key)) {
                auto value = targetMetadata->customData()->value(key);
                changes << Change(Change::Type::Metadata, tr("Removed custom data %1 [%2]").arg(key, value));
                if (!m_dryRun) {
                    targetMetadata->customData()->remove(key);
                }
            }
        }

        // Transfer new/existing keys
        for (const auto& key : sourceCustomDataKeys) {
            // Don't merge auto-generated keys
            if (sourceMetadata->customData()->isAutoGenerated(key)) {
                continue;
            }

            auto sourceValue = sourceMetadata->customData()->value(key);
            auto targetValue = targetMetadata->customData()->value(key);
            // Merge only if the values are not the same.
            if (sourceValue != targetValue) {
                changes << Change(Change::Type::Metadata, tr("Adding custom data %1 [%2]").arg(key, sourceValue));
                if (!m_dryRun) {
                    targetMetadata->customData()->set(key, sourceValue);
                }
            }
        }
    }

    return changes;
}
