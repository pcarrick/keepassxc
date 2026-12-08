/*
 *  Copyright (C) 2026 KeePassXC Team <team@keepassxc.org>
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

#include "TestMerge.h"
#include "mock/MockClock.h"

#include "core/Merger.h"
#include "core/Metadata.h"
#include "crypto/Crypto.h"

#include <QSignalSpy>
#include <QTest>

QTEST_GUILESS_MAIN(TestMerge)

namespace
{
    MockClock* m_clock = nullptr;

    // Counts the merge's "contains conflicting changes" warnings while it exists
    class ConflictWarningCounter
    {
    public:
        ConflictWarningCounter()
        {
            s_count = 0;
            s_previous = qInstallMessageHandler(handler);
        }
        ~ConflictWarningCounter()
        {
            qInstallMessageHandler(s_previous);
        }
        int count() const
        {
            return s_count;
        }

    private:
        static void handler(QtMsgType type, const QMessageLogContext& context, const QString& message)
        {
            if (type == QtWarningMsg && message.contains("contains conflicting changes")) {
                ++s_count;
            }
            s_previous(type, context, message);
        }
        static inline int s_count = 0;
        static inline QtMessageHandler s_previous = nullptr;
    };
} // namespace

void TestMerge::initTestCase()
{
    qRegisterMetaType<Entry*>("Entry*");
    qRegisterMetaType<Group*>("Group*");
    QVERIFY(Crypto::init());
    QLocale::setDefault(QLocale::c());
}

void TestMerge::init()
{
    Q_ASSERT(m_clock == nullptr);
    m_clock = new MockClock(2010, 5, 5, 10, 30, 10);
    MockClock::setup(m_clock);
}

void TestMerge::cleanup()
{
    MockClock::teardown();
    m_clock = nullptr;
}

/**
 * Merge an existing database into a new one.
 * All the entries of the existing should end
 * up in the new one.
 */
void TestMerge::testMergeIntoNew()
{
    QScopedPointer<Database> dbSource(createTestDatabase());
    QScopedPointer<Database> dbDestination(new Database());

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QCOMPARE(dbDestination->rootGroup()->children().size(), 2);
    QCOMPARE(dbDestination->rootGroup()->children().at(0)->entries().size(), 2);
    // Test for retention of history
    QCOMPARE(dbDestination->rootGroup()->children().at(0)->entries().at(0)->historyItems().isEmpty(), false);
}

/**
 * Merging when no changes occurred should not
 * have any side effect.
 */
void TestMerge::testMergeNoChanges()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);
    QCOMPARE(dbSource->rootGroup()->entriesRecursive().size(), 2);

    m_clock->advanceSecond(1);

    Merger merger1(dbSource.data(), dbDestination.data());
    auto changes = merger1.merge();

    QVERIFY(changes.isEmpty());
    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);
    QCOMPARE(dbSource->rootGroup()->entriesRecursive().size(), 2);

    m_clock->advanceSecond(1);

    Merger merger2(dbSource.data(), dbDestination.data());
    changes = merger2.merge();

    QVERIFY(changes.isEmpty());
    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);
    QCOMPARE(dbSource->rootGroup()->entriesRecursive().size(), 2);
}

/**
 * Merging without database custom data (used by imports and KeeShare)
 */
void TestMerge::testMergeCustomData()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);
    QCOMPARE(dbSource->rootGroup()->entriesRecursive().size(), 2);

    dbDestination->metadata()->customData()->set("TEST_CUSTOM_DATA", "OLD TESTING");

    m_clock->advanceSecond(1);

    dbSource->metadata()->customData()->set("TEST_CUSTOM_DATA", "TESTING");

    // First check that the custom data is not merged when skipped
    Merger merger1(dbSource.data(), dbDestination.data());
    merger1.setSkipDatabaseCustomData(true);
    auto changes = merger1.merge();

    QVERIFY(changes.isEmpty());
    QCOMPARE(dbDestination->metadata()->customData()->value("TEST_CUSTOM_DATA"), QString("OLD TESTING"));

    // Second check that the custom data is merged otherwise
    Merger merger2(dbSource.data(), dbDestination.data());
    changes = merger2.merge();

    QCOMPARE(changes.size(), 1);
    QCOMPARE(dbDestination->metadata()->customData()->value("TEST_CUSTOM_DATA"), QString("TESTING"));
}

/**
 * If the entry is updated in the source database, the update
 * should propagate in the destination database.
 */
void TestMerge::testResolveConflictNewer()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    // sanity check
    QPointer<Group> groupSourceInitial = dbSource->rootGroup()->findChildByName("group1");
    QVERIFY(groupSourceInitial != nullptr);
    QCOMPARE(groupSourceInitial->entries().size(), 2);

    QPointer<Group> groupDestinationInitial = dbSource->rootGroup()->findChildByName("group1");
    QVERIFY(groupDestinationInitial != nullptr);
    QCOMPARE(groupDestinationInitial->entries().size(), 2);

    QPointer<Entry> entrySourceInitial = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entrySourceInitial != nullptr);
    QVERIFY(entrySourceInitial->group() == groupSourceInitial);

    const TimeInfo entrySourceInitialTimeInfo = entrySourceInitial->timeInfo();
    const TimeInfo groupSourceInitialTimeInfo = groupSourceInitial->timeInfo();
    const TimeInfo groupDestinationInitialTimeInfo = groupDestinationInitial->timeInfo();

    // Make sure the two changes have a different timestamp.
    m_clock->advanceSecond(1);
    // make this entry newer than in destination db
    entrySourceInitial->beginUpdate();
    entrySourceInitial->setPassword("password");
    entrySourceInitial->endUpdate();

    const TimeInfo entrySourceUpdatedTimeInfo = entrySourceInitial->timeInfo();
    const TimeInfo groupSourceUpdatedTimeInfo = groupSourceInitial->timeInfo();

    QVERIFY(entrySourceInitialTimeInfo != entrySourceUpdatedTimeInfo);
    QVERIFY(groupSourceInitialTimeInfo == groupSourceUpdatedTimeInfo);
    QVERIFY(groupSourceInitialTimeInfo == groupDestinationInitialTimeInfo);

    // Make sure the merge changes have a different timestamp.
    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    // sanity check
    QPointer<Group> groupDestinationMerged = dbDestination->rootGroup()->findChildByName("group1");
    QVERIFY(groupDestinationMerged != nullptr);
    QCOMPARE(groupDestinationMerged->entries().size(), 2);
    QCOMPARE(groupDestinationMerged->timeInfo(), groupDestinationInitialTimeInfo);

    QPointer<Entry> entryDestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationMerged != nullptr);
    QVERIFY(entryDestinationMerged->group() != nullptr);
    QCOMPARE(entryDestinationMerged->password(), QString("password"));
    QCOMPARE(entryDestinationMerged->timeInfo(), entrySourceUpdatedTimeInfo);

    // When updating an entry, it should not end up in the
    // deleted objects.
    for (DeletedObject deletedObject : dbDestination->deletedObjects()) {
        QVERIFY(deletedObject.uuid != entryDestinationMerged->uuid());
    }
}

/**
 * If the entry is updated in the source database, and the
 * destination database after, the entry should remain the
 * same.
 */
/**
 * Each modified entry reports what happens to it: the incoming version replaces
 * the current one, is only added to its history, or conflicts on the same timestamp.
 */
void TestMerge::testMergeOutcome()
{
    auto findChange = [](const Merger::ChangeList& changes, const QUuid& uuid) -> const Merger::Change* {
        for (const auto& change : changes) {
            if (change.uuid() == uuid && change.type() == Merger::Change::Type::Modified) {
                return &change;
            }
        }
        return nullptr;
    };

    // Incoming is newer: it replaces the current entry
    {
        QScopedPointer<Database> dbDestination(createTestDatabase());
        QScopedPointer<Database> dbSource(
            createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
        Entry* entrySource = dbSource->rootGroup()->findEntryByPath("entry1");
        QVERIFY(entrySource);

        m_clock->advanceSecond(1);
        entrySource->beginUpdate();
        entrySource->setPassword("incoming");
        entrySource->endUpdate();
        m_clock->advanceSecond(1);

        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge(true);
        const auto* change = findChange(changes, entrySource->uuid());
        QVERIFY(change);
        QCOMPARE(change->outcome(), Merger::Change::Outcome::IncomingReplacesCurrent);
        QCOMPARE(change->decidedBy(), Merger::Change::DecidedBy::ModificationTime);
        QVERIFY(!change->outcomeString().isEmpty());
        QVERIFY(change->details().contains("Password"));
        QVERIFY(change->toString().contains(change->outcomeString()));
        // Both modification times are reported, the incoming one is newer
        QCOMPARE(change->sourceTime(), entrySource->timeInfo().lastModificationTime());
        QCOMPARE(change->targetTime(),
                 dbDestination->rootGroup()->findEntryByPath("entry1")->timeInfo().lastModificationTime());
        QVERIFY(change->targetTime() < change->sourceTime());
    }

    // Current is newer: it stays, the incoming version goes into history
    {
        QScopedPointer<Database> dbDestination(createTestDatabase());
        QScopedPointer<Database> dbSource(
            createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
        Entry* entrySource = dbSource->rootGroup()->findEntryByPath("entry1");
        Entry* entryDestination = dbDestination->rootGroup()->findEntryByPath("entry1");
        QVERIFY(entrySource && entryDestination);

        m_clock->advanceSecond(1);
        entrySource->beginUpdate();
        entrySource->setPassword("incoming");
        entrySource->endUpdate();
        m_clock->advanceSecond(1);
        entryDestination->beginUpdate();
        entryDestination->setPassword("mine");
        entryDestination->endUpdate();
        m_clock->advanceSecond(1);

        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge(true);
        const auto* change = findChange(changes, entrySource->uuid());
        QVERIFY(change);
        QCOMPARE(change->outcome(), Merger::Change::Outcome::IncomingAddedToHistory);
        QCOMPARE(change->targetTime(), entryDestination->timeInfo().lastModificationTime());
        QCOMPARE(change->sourceTime(), entrySource->timeInfo().lastModificationTime());
        QVERIFY(change->targetTime() > change->sourceTime());
    }

    // Both changed with the same timestamp but different contents
    {
        QScopedPointer<Database> dbDestination(createTestDatabase());
        QScopedPointer<Database> dbSource(
            createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
        Entry* entrySource = dbSource->rootGroup()->findEntryByPath("entry1");
        Entry* entryDestination = dbDestination->rootGroup()->findEntryByPath("entry1");
        QVERIFY(entrySource && entryDestination);

        // An earlier edit on the incoming side only, so its history adds something
        m_clock->advanceSecond(1);
        entrySource->beginUpdate();
        entrySource->setUsername("earlier");
        entrySource->endUpdate();

        m_clock->advanceSecond(1);
        entrySource->beginUpdate();
        entrySource->setPassword("incoming");
        entrySource->endUpdate();
        entryDestination->beginUpdate();
        entryDestination->setPassword("mine");
        entryDestination->endUpdate();
        m_clock->advanceSecond(1);

        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge(true);
        const auto* change = findChange(changes, entrySource->uuid());
        QVERIFY(change);
        QCOMPARE(change->outcome(), Merger::Change::Outcome::SameTimestampConflict);
    }

    // Same timestamp and same contents, only the statistics (last access, usage count) and history differ:
    // not a conflict, the incoming history is added
    {
        QScopedPointer<Database> dbDestination(createTestDatabase());
        QScopedPointer<Database> dbSource(
            createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
        Entry* entrySource = dbSource->rootGroup()->findEntryByPath("entry1");
        Entry* entryDestination = dbDestination->rootGroup()->findEntryByPath("entry1");
        QVERIFY(entrySource && entryDestination);

        // The incoming side reaches the same contents in two steps, so its history has an extra version
        m_clock->advanceSecond(1);
        entrySource->beginUpdate();
        entrySource->setUsername("same");
        entrySource->endUpdate();

        m_clock->advanceSecond(1);
        entrySource->beginUpdate();
        entrySource->setPassword("same");
        entrySource->endUpdate();
        entryDestination->beginUpdate();
        entryDestination->setUsername("same");
        entryDestination->setPassword("same");
        entryDestination->endUpdate();

        // Opening or copying the entry later changes only its statistics
        TimeInfo timeInfo = entryDestination->timeInfo();
        timeInfo.setLastAccessTime(m_clock->advanceMinute(5));
        timeInfo.setUsageCount(timeInfo.usageCount() + 3);
        entryDestination->setTimeInfo(timeInfo);
        m_clock->advanceSecond(1);

        ConflictWarningCounter warnings;
        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge(true);
        const auto* change = findChange(changes, entrySource->uuid());
        QVERIFY(change);
        QCOMPARE(change->outcome(), Merger::Change::Outcome::IncomingHistoryOnly);
        QCOMPARE(change->decidedBy(), Merger::Change::DecidedBy::History);
        // The outcome says history is added; Details lists only changed fields, and there are none
        QCOMPARE(change->details(), QString());
        QCOMPARE(warnings.count(), 0);
    }

    // Same as above, but the incoming entry was moved twice: the merge moves the current entry first,
    // so the two previous parent groups differ. That is location information, not a conflict
    {
        QScopedPointer<Database> dbDestination(createTestDatabase());
        QScopedPointer<Database> dbSource(
            createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
        Entry* entrySource = dbSource->rootGroup()->findEntryByPath("entry1");
        Entry* entryDestination = dbDestination->rootGroup()->findEntryByPath("entry1");
        QVERIFY(entrySource && entryDestination);

        // Moved before the edits, so the moves don't change which version is newer
        m_clock->advanceSecond(1);
        entrySource->setGroup(dbSource->rootGroup());
        m_clock->advanceSecond(1);
        entrySource->setGroup(dbSource->rootGroup()->findChildByName("group2"));

        m_clock->advanceSecond(1);
        entrySource->beginUpdate();
        entrySource->setUsername("same");
        entrySource->endUpdate();

        m_clock->advanceSecond(1);
        entrySource->beginUpdate();
        entrySource->setPassword("same");
        entrySource->endUpdate();
        entryDestination->beginUpdate();
        entryDestination->setUsername("same");
        entryDestination->setPassword("same");
        entryDestination->endUpdate();

        m_clock->advanceSecond(1);

        ConflictWarningCounter warnings;
        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge();
        const auto* change = findChange(changes, entrySource->uuid());
        QVERIFY(change);
        QCOMPARE(change->outcome(), Merger::Change::Outcome::IncomingHistoryOnly);
        QCOMPARE(entryDestination->group()->name(), QString("group2"));
        QCOMPARE(warnings.count(), 0);
        // The move is reported separately and decided by the location changed time
        const auto moved = std::find_if(changes.cbegin(), changes.cend(), [&](const Merger::Change& c) {
            return c.uuid() == entrySource->uuid() && c.type() == Merger::Change::Type::Moved;
        });
        QVERIFY(moved != changes.cend());
        QCOMPARE(moved->decidedBy(), Merger::Change::DecidedBy::LocationChanged);
    }

    // Added entries carry no outcome
    {
        QScopedPointer<Database> dbDestination(createTestDatabase());
        QScopedPointer<Database> dbSource(
            createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
        auto* newEntry = new Entry();
        newEntry->setUuid(QUuid::createUuid());
        newEntry->setTitle("new entry");
        newEntry->setGroup(dbSource->rootGroup());
        m_clock->advanceSecond(1);

        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge(true);
        bool found = false;
        for (const auto& change : changes) {
            if (change.uuid() == newEntry->uuid()) {
                QCOMPARE(change.type(), Merger::Change::Type::Added);
                QCOMPARE(change.outcome(), Merger::Change::Outcome::None);
                QCOMPARE(change.decidedBy(), Merger::Change::DecidedBy::NotInTarget);
                QVERIFY(change.outcomeString().isEmpty());
                // Only the incoming side has a time
                QVERIFY(!change.targetTime().isValid());
                QCOMPARE(change.sourceTime(), newEntry->timeInfo().lastModificationTime());
                found = true;
            }
        }
        QVERIFY(found);
    }
}

/**
 * A merge that adds older versions to a full history reports how many the history limits drop,
 * and from which side. Versions the current history would lose anyway don't count.
 */
void TestMerge::testMergeHistoryLimit()
{
    const QUuid uuid = QUuid::createUuid();
    auto day = [](int d) { return QDateTime(QDate(2020, 1, d), QTime(9, 0), QTimeZone::UTC); };
    // An entry with the given current time and older versions, all in the same location
    auto addEntry = [&](Database* db, int current, const QList<int>& history) {
        auto* entry = new Entry();
        entry->setUpdateTimeinfo(false);
        entry->setUuid(uuid);
        entry->setGroup(db->rootGroup());
        for (int d : history) {
            auto* version = new Entry();
            version->setUpdateTimeinfo(false);
            version->setUuid(uuid);
            version->setPassword(QString("version %1").arg(d));
            TimeInfo versionTime;
            versionTime.setLastModificationTime(day(d));
            version->setTimeInfo(versionTime);
            entry->addHistoryItem(version);
        }
        entry->setPassword(QString("current %1").arg(current));
        TimeInfo timeInfo;
        timeInfo.setLastModificationTime(day(current));
        timeInfo.setLocationChanged(day(1));
        entry->setTimeInfo(timeInfo);
        return entry;
    };
    struct Case
    {
        const char* name;
        int yoursCurrent;
        QList<int> yoursHistory;
        int incomingCurrent;
        QList<int> incomingHistory;
        int maxItems;
        int droppedYours;
        int droppedIncoming;
    };
    const QList<Case> cases = {
        // Incoming versions (4, 5, 10) are newer than your old ones (1, 2, 3): yours are pushed out
        {"yours dropped", 20, {1, 2, 3}, 10, {4, 5}, 3, 3, 0},
        // Mixed: kept are 10 to 13; your 3 and incoming 4 are dropped
        {"both dropped", 20, {3, 11, 13}, 10, {4, 12}, 4, 1, 1},
        // Limit lowered to 2 after the fact: 1 would go anyway, only 2 is lost because of the merge
        {"already over the limit", 20, {1, 2, 3}, 10, {}, 2, 1, 0},
    };
    for (const auto& c : cases) {
        QScopedPointer<Database> dbDestination(new Database());
        QScopedPointer<Database> dbSource(new Database());
        dbDestination->metadata()->setHistoryMaxItems(c.maxItems);
        auto* yours = addEntry(dbDestination.data(), c.yoursCurrent, c.yoursHistory);
        addEntry(dbSource.data(), c.incomingCurrent, c.incomingHistory);

        // The preview reports the drop, and the real merge drops exactly that
        const auto preview = Merger(dbSource.data(), dbDestination.data()).merge(true);
        QCOMPARE(preview.size(), 1);
        QVERIFY2(preview.first().droppedTargetHistory() == c.droppedYours, c.name);
        QVERIFY2(preview.first().droppedSourceHistory() == c.droppedIncoming, c.name);
        QVERIFY2(!preview.first().droppedHistoryString().isEmpty(), c.name);
        QVERIFY2(preview.first().toString().contains(preview.first().droppedHistoryString()), c.name);

        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge();
        QVERIFY2(changes == preview, c.name);
        QVERIFY2(yours->historyItems().size() == c.maxItems, c.name);
    }

    // Incoming versions older than all of yours don't fit: nothing changes, so there is no row
    {
        QScopedPointer<Database> dbDestination(new Database());
        QScopedPointer<Database> dbSource(new Database());
        dbDestination->metadata()->setHistoryMaxItems(3);
        auto* yours = addEntry(dbDestination.data(), 20, {11, 12, 13});
        addEntry(dbSource.data(), 10, {4, 5});
        QVERIFY(Merger(dbSource.data(), dbDestination.data()).merge(true).isEmpty());
        QCOMPARE(yours->historyItems().size(), 3);
    }

    // Room in the history: nothing is dropped and there is no warning
    {
        QScopedPointer<Database> dbDestination(new Database());
        QScopedPointer<Database> dbSource(new Database());
        dbDestination->metadata()->setHistoryMaxItems(10);
        addEntry(dbDestination.data(), 20, {1, 2, 3});
        addEntry(dbSource.data(), 10, {4, 5});
        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge(true);
        QCOMPARE(changes.size(), 1);
        QCOMPARE(changes.first().droppedTargetHistory(), 0);
        QCOMPARE(changes.first().droppedSourceHistory(), 0);
        QVERIFY(changes.first().droppedHistoryString().isEmpty());
    }
}

/**
 * The preview (dry run) doesn't move or rename anything, the real merge does as it goes. Both
 * have to report the same changes, with each item named and placed as it is before the merge.
 */
void TestMerge::testMergePreviewMatchesMerge()
{
    auto day = [](int d) { return QDateTime(QDate(2020, 1, d), QTime(9, 0), QTimeZone::UTC); };
    auto setTimes = [](auto* item, const QDateTime& modified, const QDateTime& locationChanged) {
        TimeInfo timeInfo = item->timeInfo();
        timeInfo.setLastModificationTime(modified);
        timeInfo.setLocationChanged(locationChanged);
        item->setTimeInfo(timeInfo);
    };

    QScopedPointer<Database> dbDestination(new Database());
    auto* home = new Group();
    home->setName("Home");
    home->setParent(dbDestination->rootGroup());
    auto* archive = new Group();
    archive->setName("Archive");
    archive->setParent(dbDestination->rootGroup());
    auto* hobbies = new Group();
    hobbies->setName("Hobbies");
    hobbies->setParent(home);
    for (auto* group : {home, archive, hobbies}) {
        group->setUuid(QUuid::createUuid());
        group->setUpdateTimeinfo(false);
        setTimes(group, day(1), day(1));
    }
    // Moved and changed on incoming (Home → Archive)
    auto* library = new Entry();
    library->setUuid(QUuid::createUuid());
    library->setUpdateTimeinfo(false);
    library->setTitle("Library");
    library->setPassword("old");
    library->setGroup(home);
    setTimes(library, day(2), day(1));
    // Changed on incoming, inside a group incoming moved (Home → Archive) and renamed (Hobbies → Sport)
    auto* chess = new Entry();
    chess->setUuid(QUuid::createUuid());
    chess->setUpdateTimeinfo(false);
    chess->setTitle("Chess");
    chess->setPassword("old");
    chess->setGroup(hobbies);
    setTimes(chess, day(2), day(1));

    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
    auto* sourceArchive = dbSource->rootGroup()->findGroupByUuid(archive->uuid());
    auto* sourceHobbies = dbSource->rootGroup()->findGroupByUuid(hobbies->uuid());
    sourceHobbies->setParent(sourceArchive);
    sourceHobbies->setName("Sport");
    setTimes(sourceHobbies, day(5), day(5));
    auto* sourceLibrary = dbSource->rootGroup()->findEntryByUuid(library->uuid());
    sourceLibrary->setGroup(sourceArchive);
    sourceLibrary->setPassword("new");
    setTimes(sourceLibrary, day(4), day(5));
    auto* sourceChess = dbSource->rootGroup()->findEntryByUuid(chess->uuid());
    sourceChess->setPassword("new");
    setTimes(sourceChess, day(4), day(1));

    // A real merge replaces entries that incoming changed, so keep the UUIDs
    const QUuid libraryUuid = library->uuid();
    const QUuid chessUuid = chess->uuid();
    const QUuid hobbiesUuid = hobbies->uuid();
    const QString homePath = home->fullPath();
    const QString hobbiesPath = hobbies->fullPath();

    const auto preview = Merger(dbSource.data(), dbDestination.data()).merge(true);
    const auto changes = Merger(dbSource.data(), dbDestination.data()).merge();
    QCOMPARE(changes, preview);

    // The real merge did move and rename them
    QVERIFY(dbDestination->rootGroup()->findEntryByUuid(libraryUuid)->group()->fullPath().endsWith("/Archive"));
    QVERIFY(dbDestination->rootGroup()->findEntryByUuid(chessUuid)->group()->fullPath().endsWith("/Archive/Sport"));

    // The rows name them as they were: Library in Home, Chess and the group in Home/Hobbies
    int libraryRows = 0;
    int chessRows = 0;
    int hobbiesRows = 0;
    for (const auto& change : preview) {
        if (change.uuid() == libraryUuid) {
            ++libraryRows;
            QCOMPARE(change.group(), homePath);
            QCOMPARE(change.title(), QString("Library"));
        } else if (change.uuid() == chessUuid) {
            ++chessRows;
            QCOMPARE(change.group(), hobbiesPath);
        } else if (change.uuid() == hobbiesUuid) {
            ++hobbiesRows;
            QCOMPARE(change.group(), hobbiesPath);
        }
    }
    // Library: Moved + Modified; Chess: Modified; Hobbies: Moved + Modified (renamed)
    QCOMPARE(libraryRows, 2);
    QCOMPARE(chessRows, 1);
    QCOMPARE(hobbiesRows, 2);

    // Moved rows name the group the item was in before: Home, for the entry and for the group
    int movedRows = 0;
    for (const auto& change : preview) {
        if (change.type() == Merger::Change::Type::Moved) {
            ++movedRows;
            QCOMPARE(change.details(), QString("Previous location: Home"));
        }
    }
    QCOMPARE(movedRows, 2);
}

/**
 * Both sides changed an item at the same time: yours is kept and the incoming change is dropped.
 * That always gets a conflict row, also when there is no history to add and for groups.
 */
void TestMerge::testMergeSameTimeConflictRows()
{
    const QDateTime time(QDate(2020, 1, 10), QTime(9, 0), QTimeZone::UTC);
    QScopedPointer<Database> dbDestination(new Database());
    auto* group = new Group();
    group->setUuid(QUuid::createUuid());
    group->setName("Clubs");
    group->setNotes("Thursdays");
    group->setParent(dbDestination->rootGroup());
    auto* quietGroup = new Group();
    quietGroup->setUuid(QUuid::createUuid());
    quietGroup->setName("Quiet");
    quietGroup->setParent(dbDestination->rootGroup());
    auto* entry = new Entry();
    entry->setUuid(QUuid::createUuid());
    entry->setTitle("Printer");
    entry->setPassword("yours");
    entry->setGroup(dbDestination->rootGroup());
    auto* opened = new Entry();
    opened->setUuid(QUuid::createUuid());
    opened->setTitle("Opened");
    opened->setGroup(dbDestination->rootGroup());
    for (auto* item : {group, quietGroup}) {
        item->setUpdateTimeinfo(false);
        TimeInfo timeInfo = item->timeInfo();
        timeInfo.setLastModificationTime(time);
        item->setTimeInfo(timeInfo);
    }
    for (auto* item : {entry, opened}) {
        item->setUpdateTimeinfo(false);
        TimeInfo timeInfo = item->timeInfo();
        timeInfo.setLastModificationTime(time);
        item->setTimeInfo(timeInfo);
    }

    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
    // Changed at the same time on incoming
    auto* sourceGroup = dbSource->rootGroup()->findGroupByUuid(group->uuid());
    sourceGroup->setUpdateTimeinfo(false);
    sourceGroup->setNotes("Tuesdays");
    // Set the time again: the cloned group doesn't have the original's time
    TimeInfo sourceGroupTime = sourceGroup->timeInfo();
    sourceGroupTime.setLastModificationTime(time);
    sourceGroupTime.setLocationChanged(group->timeInfo().locationChanged());
    sourceGroup->setTimeInfo(sourceGroupTime);
    auto* sourceEntry = dbSource->rootGroup()->findEntryByUuid(entry->uuid());
    sourceEntry->setUpdateTimeinfo(false);
    sourceEntry->setPassword("incoming");
    // Only opened more often on incoming: not a conflict
    auto* sourceOpened = dbSource->rootGroup()->findEntryByUuid(opened->uuid());
    sourceOpened->setUpdateTimeinfo(false);
    TimeInfo openedTime = sourceOpened->timeInfo();
    openedTime.setUsageCount(5);
    openedTime.setLastAccessTime(time.addDays(3));
    sourceOpened->setTimeInfo(openedTime);

    const auto preview = Merger(dbSource.data(), dbDestination.data()).merge(true);
    QCOMPARE(preview.size(), 2);
    for (const auto& change : preview) {
        QCOMPARE(change.type(), Merger::Change::Type::Modified);
        QCOMPARE(change.outcome(), Merger::Change::Outcome::SameTimestampConflict);
        QCOMPARE(change.decidedBy(), Merger::Change::DecidedBy::ModificationTime);
    }
    QVERIFY(preview.at(0).isGroup() != preview.at(1).isGroup());
    for (const auto& change : preview) {
        QCOMPARE(change.details(), change.isGroup() ? QString("Notes") : QString("Password"));
        QCOMPARE(change.uuid(), change.isGroup() ? group->uuid() : entry->uuid());
    }

    // The real merge reports the same and keeps yours
    const auto changes = Merger(dbSource.data(), dbDestination.data()).merge();
    QCOMPARE(changes, preview);
    QCOMPARE(group->notes(), QString("Thursdays"));
    QCOMPARE(dbDestination->rootGroup()->findEntryByUuid(entry->uuid())->password(), QString("yours"));
}

namespace
{
    QDateTime testDay(int d)
    {
        return QDateTime(QDate(2020, 1, d), QTime(9, 0), QTimeZone::UTC);
    }

    template <typename T> void setTestTimes(T* item, int modified, int locationChanged)
    {
        item->setUpdateTimeinfo(false);
        TimeInfo timeInfo = item->timeInfo();
        timeInfo.setLastModificationTime(testDay(modified));
        timeInfo.setLocationChanged(testDay(locationChanged));
        item->setTimeInfo(timeInfo);
    }

    Group* addTestGroup(Group* parent, const QString& name)
    {
        auto* group = new Group();
        group->setUuid(QUuid::createUuid());
        group->setName(name);
        group->setParent(parent);
        setTestTimes(group, 1, 1);
        return group;
    }

    Entry* addTestEntry(Group* group, const QString& title, const QString& password)
    {
        auto* entry = new Entry();
        entry->setUuid(QUuid::createUuid());
        entry->setUpdateTimeinfo(false);
        entry->setTitle(title);
        entry->setPassword(password);
        entry->setGroup(group);
        setTestTimes(entry, 2, 1);
        return entry;
    }

    Merger::ChangeList::const_iterator
    findRow(const Merger::ChangeList& changes, const QUuid& uuid, Merger::Change::Type type)
    {
        return std::find_if(changes.cbegin(), changes.cend(), [&](const Merger::Change& change) {
            return change.uuid() == uuid && change.type() == type;
        });
    }
} // namespace

/**
 * Unticked rows are reported but not merged; each row of an item is chosen on its own. With no selection
 * the merge does what it did before.
 */
void TestMerge::testMergeSelection()
{
    using Type = Merger::Change::Type;
    QScopedPointer<Database> dbDestination(new Database());
    auto* root = dbDestination->rootGroup();
    auto* home = addTestGroup(root, "Home");
    auto* archive = addTestGroup(root, "Archive");
    auto* hobbies = addTestGroup(home, "Hobbies");
    auto* bank = addTestEntry(home, "Bank", "bank-old");
    auto* library = addTestEntry(home, "Library", "lib-old");
    auto* forum = addTestEntry(home, "Forum", "forum");

    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
    auto* sourceRoot = dbSource->rootGroup();
    auto* sourceHome = sourceRoot->findGroupByUuid(home->uuid());
    auto* sourceArchive = sourceRoot->findGroupByUuid(archive->uuid());
    // The cloned groups don't keep their times
    for (auto* group : {sourceHome, sourceArchive}) {
        setTestTimes(group, 1, 1);
    }
    // Bank: newer password on incoming
    auto* sourceBank = sourceRoot->findEntryByUuid(bank->uuid());
    sourceBank->setPassword("bank-new");
    setTestTimes(sourceBank, 5, 1);
    // Library: moved to Archive and changed on incoming (two rows)
    auto* sourceLibrary = sourceRoot->findEntryByUuid(library->uuid());
    sourceLibrary->setGroup(sourceArchive);
    sourceLibrary->setPassword("lib-new");
    setTestTimes(sourceLibrary, 5, 6);
    // Forum: moved to Archive on incoming
    auto* sourceForum = sourceRoot->findEntryByUuid(forum->uuid());
    sourceForum->setGroup(sourceArchive);
    setTestTimes(sourceForum, 2, 6);
    // Hobbies: renamed and moved to Archive on incoming
    auto* sourceHobbies = sourceRoot->findGroupByUuid(hobbies->uuid());
    sourceHobbies->setParent(sourceArchive);
    sourceHobbies->setName("Sport");
    setTestTimes(sourceHobbies, 5, 6);
    // Added on incoming: an entry, and a group with an entry inside
    auto* airline = addTestEntry(sourceHome, "Airline", "fly");
    setTestTimes(airline, 5, 5);
    auto* travel = addTestGroup(sourceRoot, "Travel");
    setTestTimes(travel, 5, 5);
    auto* hotel = addTestEntry(travel, "Hotel", "sleep");
    setTestTimes(hotel, 5, 5);

    const QUuid bankUuid = bank->uuid();
    const QUuid libraryUuid = library->uuid();

    const auto preview = Merger(dbSource.data(), dbDestination.data()).merge(true);
    // Bank, Library (moved + contents), Forum, Hobbies (moved + renamed), Airline, Travel, Hotel
    QCOMPARE(preview.size(), 9);
    for (const auto& change : preview) {
        QVERIFY(change.tickedByDefault());
    }

    // Untick: Bank's contents, Library's move (its contents stay ticked), Forum's move, Hobbies' rename
    // (its move stays ticked), the Airline entry, and the Travel group with Hotel inside
    QHash<Merger::Change::Key, bool> selection;
    selection.insert({bankUuid, Type::Modified, false}, false);
    selection.insert({libraryUuid, Type::Moved, false}, false);
    selection.insert({forum->uuid(), Type::Moved, false}, false);
    selection.insert({hobbies->uuid(), Type::Modified, true}, false);
    selection.insert({airline->uuid(), Type::Added, false}, false);
    selection.insert({travel->uuid(), Type::Added, true}, false);
    selection.insert({hotel->uuid(), Type::Added, false}, false);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.setSelection(selection);
    const auto changes = merger.merge();
    // Every row is still reported, as in the preview
    QCOMPARE(changes, preview);

    QCOMPARE(root->findEntryByUuid(bankUuid)->password(), QString("bank-old"));
    auto* libraryAfter = root->findEntryByUuid(libraryUuid);
    QCOMPARE(libraryAfter->group(), home);
    QCOMPARE(libraryAfter->password(), QString("lib-new"));
    QCOMPARE(forum->group(), home);
    QCOMPARE(hobbies->parentGroup(), archive);
    QCOMPARE(hobbies->name(), QString("Hobbies"));
    QVERIFY(!root->findEntryByUuid(airline->uuid()));
    QVERIFY(!root->findGroupByUuid(travel->uuid()));
    QVERIFY(!root->findEntryByUuid(hotel->uuid()));

    // A second merge with everything ticked makes the rest of the changes. Library's move isn't offered
    // again: taking the incoming contents also took its "location changed" time (as the merge always
    // did), so the move counts as decided
    const auto rest = Merger(dbSource.data(), dbDestination.data()).merge();
    QVERIFY(findRow(rest, bankUuid, Type::Modified) != rest.cend());
    QVERIFY(findRow(rest, libraryUuid, Type::Moved) == rest.cend());
    QVERIFY(findRow(rest, libraryUuid, Type::Modified) == rest.cend());
    QVERIFY(findRow(rest, forum->uuid(), Type::Moved) != rest.cend());
    QCOMPARE(root->findEntryByUuid(bankUuid)->password(), QString("bank-new"));
    QCOMPARE(root->findEntryByUuid(libraryUuid)->group(), home);
    QCOMPARE(forum->group(), archive);
    QCOMPARE(hobbies->name(), QString("Sport"));
    QVERIFY(root->findEntryByUuid(hotel->uuid()));
    QCOMPARE(root->findEntryByUuid(hotel->uuid())->group()->name(), QString("Travel"));
}

/**
 * A same-time conflict keeps yours unless its row is ticked; then the incoming version is taken and
 * yours goes to the history (groups: the incoming settings replace yours).
 */
void TestMerge::testMergeSelectedDeletions()
{
    // The merge window's deletion rules (Synchronize mode with a selection): every deletion is a row,
    // made only when ticked; an item deleted in yours but still in incoming comes back only when ticked
    using Type = Merger::Change::Type;
    using Outcome = Merger::Change::Outcome;
    struct Uuids
    {
        QUuid router, admin, devices, tablet, lab, scope, kept, forum, retired, pager;
    } id;
    for (auto* uuid : {&id.router,
                       &id.admin,
                       &id.devices,
                       &id.tablet,
                       &id.lab,
                       &id.scope,
                       &id.kept,
                       &id.forum,
                       &id.retired,
                       &id.pager}) {
        *uuid = QUuid::createUuid();
    }
    // Yours and incoming, each time new: incoming deleted Router, Admin (edited in yours after the
    // deletion), the Devices group with Tablet, and Scope in the Lab group (Lab itself holds Kept, which
    // incoming didn't delete). Yours deleted Forum and the Retired group with Pager, still in incoming
    auto build = [&](QScopedPointer<Database>& yours, QScopedPointer<Database>& incoming) {
        yours.reset(new Database());
        incoming.reset(new Database());
        auto entry = [](Group* group, const QUuid& uuid, const QString& title, int modified) {
            auto* item = addTestEntry(group, title, title.toLower());
            item->setUuid(uuid);
            setTestTimes(item, modified, 1);
            return item;
        };
        auto group = [](Group* parent, const QUuid& uuid, const QString& name) {
            auto* item = addTestGroup(parent, name);
            item->setUuid(uuid);
            return item;
        };
        auto* root = yours->rootGroup();
        entry(root, id.router, "Router", 2);
        entry(root, id.admin, "Admin", 10);
        entry(group(root, id.devices, "Devices"), id.tablet, "Tablet", 2);
        auto* lab = group(root, id.lab, "Lab");
        entry(lab, id.scope, "Scope", 2);
        entry(lab, id.kept, "Kept", 2);
        auto* sourceRoot = incoming->rootGroup();
        incoming->rootGroup()->setUuid(root->uuid());
        auto* sourceLab = group(sourceRoot, id.lab, "Lab");
        entry(sourceLab, id.kept, "Kept", 2);
        entry(sourceRoot, id.forum, "Forum", 2);
        entry(group(sourceRoot, id.retired, "Retired"), id.pager, "Pager", 2);
        QList<DeletedObject> incomingDeletions;
        for (const auto& uuid : {id.router, id.admin, id.devices, id.tablet, id.scope}) {
            incomingDeletions << DeletedObject{uuid, testDay(5)};
        }
        incoming->setDeletedObjects(incomingDeletions);
        QList<DeletedObject> yourDeletions;
        for (const auto& uuid : {id.forum, id.retired, id.pager}) {
            yourDeletions << DeletedObject{uuid, testDay(5)};
        }
        yours->setDeletedObjects(yourDeletions);
    };
    auto merge =
        [](Database* incoming, Database* yours, const QHash<Merger::Change::Key, bool>& selection, bool dryRun) {
            Merger merger(incoming, yours);
            merger.setForcedMergeMode(Group::Synchronize);
            merger.setSelection(selection);
            return merger.merge(dryRun);
        };
    auto deletionRecorded = [](Database* db, const QUuid& uuid) { return db->containsDeletedObject(uuid); };

    QScopedPointer<Database> yours;
    QScopedPointer<Database> incoming;
    build(yours, incoming);
    const auto preview = merge(incoming.data(), yours.data(), {}, true);
    auto row = [&](const QUuid& uuid, Type type) {
        const auto it = findRow(preview, uuid, type);
        return it == preview.cend() ? Merger::Change() : *it;
    };
    // Deleted on incoming: unticked by default
    QCOMPARE(row(id.router, Type::Deleted).outcome(), Outcome::None);
    QVERIFY(!row(id.router, Type::Deleted).tickedByDefault());
    QCOMPARE(row(id.admin, Type::Deleted).outcome(), Outcome::TargetNewerThanDeletion);
    QVERIFY(!row(id.admin, Type::Deleted).tickedByDefault());
    QCOMPARE(row(id.tablet, Type::Deleted).type(), Type::Deleted);
    QVERIFY(row(id.devices, Type::Deleted).isGroup());
    QCOMPARE(row(id.scope, Type::Deleted).type(), Type::Deleted);
    // Lab holds Kept, which incoming didn't delete: no row for Lab
    QVERIFY(findRow(preview, id.lab, Type::Deleted) == preview.cend());
    // Deleted in yours: an "Added" row, ticked by default, saying so
    for (const auto& uuid : {id.forum, id.retired, id.pager}) {
        QCOMPARE(row(uuid, Type::Added).outcome(), Outcome::DeletedInTarget);
        QVERIFY(row(uuid, Type::Added).tickedByDefault());
    }

    // Default ticks: nothing deleted, nothing recorded; the items deleted in yours come back
    QCOMPARE(merge(incoming.data(), yours.data(), {}, false), preview);
    auto* root = yours->rootGroup();
    for (const auto& uuid : {id.router, id.admin, id.tablet, id.scope, id.kept, id.forum, id.pager}) {
        QVERIFY(root->findEntryByUuid(uuid));
        QVERIFY(!deletionRecorded(yours.data(), uuid));
    }
    QVERIFY(root->findGroupByUuid(id.devices));
    QVERIFY(root->findGroupByUuid(id.retired));
    QVERIFY(!deletionRecorded(yours.data(), id.retired));

    // Every deletion ticked, nothing deleted in yours brought back
    build(yours, incoming);
    QHash<Merger::Change::Key, bool> selection;
    for (const auto& uuid : {id.router, id.admin, id.tablet, id.scope}) {
        selection.insert({uuid, Type::Deleted, false}, true);
    }
    selection.insert({id.devices, Type::Deleted, true}, true);
    for (const auto& uuid : {id.forum, id.pager}) {
        selection.insert({uuid, Type::Added, false}, false);
    }
    selection.insert({id.retired, Type::Added, true}, false);
    QCOMPARE(merge(incoming.data(), yours.data(), selection, false), preview);
    root = yours->rootGroup();
    for (const auto& uuid : {id.router, id.admin, id.tablet, id.scope}) {
        QVERIFY(!root->findEntryByUuid(uuid));
        QVERIFY(deletionRecorded(yours.data(), uuid));
    }
    QVERIFY(!root->findGroupByUuid(id.devices));
    QVERIFY(deletionRecorded(yours.data(), id.devices));
    QVERIFY(root->findGroupByUuid(id.lab));
    QVERIFY(root->findEntryByUuid(id.kept));
    QVERIFY(!root->findEntryByUuid(id.forum));
    QVERIFY(!root->findGroupByUuid(id.retired));
    for (const auto& uuid : {id.forum, id.retired, id.pager}) {
        QVERIFY(deletionRecorded(yours.data(), uuid));
    }

    // A ticked group with something unticked inside stays, and its deletion isn't recorded
    build(yours, incoming);
    selection.clear();
    selection.insert({id.devices, Type::Deleted, true}, true);
    QCOMPARE(merge(incoming.data(), yours.data(), selection, false), preview);
    QVERIFY(yours->rootGroup()->findGroupByUuid(id.devices));
    QVERIFY(yours->rootGroup()->findEntryByUuid(id.tablet));
    QVERIFY(!deletionRecorded(yours.data(), id.devices));

    // Without a selection (KeeShare, remote sync) deletions work as before: applied, and an item deleted in
    // yours is added and deleted again
    build(yours, incoming);
    Merger merger(incoming.data(), yours.data());
    merger.setForcedMergeMode(Group::Synchronize);
    merger.merge();
    root = yours->rootGroup();
    QVERIFY(!root->findEntryByUuid(id.router));
    QVERIFY(root->findEntryByUuid(id.admin));
    QVERIFY(!root->findGroupByUuid(id.devices));
    QVERIFY(!root->findEntryByUuid(id.forum));
}

void TestMerge::testMergeSelectionConflicts()
{
    using Type = Merger::Change::Type;
    QScopedPointer<Database> dbDestination(new Database());
    auto* root = dbDestination->rootGroup();
    auto* clubs = addTestGroup(root, "Clubs");
    clubs->setNotes("Thursdays");
    auto* printer = addTestEntry(root, "Printer", "printer-A");

    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));
    auto* sourceClubs = dbSource->rootGroup()->findGroupByUuid(clubs->uuid());
    sourceClubs->setUpdateTimeinfo(false);
    sourceClubs->setNotes("Tuesdays");
    setTestTimes(sourceClubs, 1, 1);
    auto* sourcePrinter = dbSource->rootGroup()->findEntryByUuid(printer->uuid());
    sourcePrinter->setUpdateTimeinfo(false);
    sourcePrinter->setPassword("printer-B");
    const QUuid printerUuid = printer->uuid();

    const auto preview = Merger(dbSource.data(), dbDestination.data()).merge(true);
    QCOMPARE(preview.size(), 2);
    for (const auto& change : preview) {
        QCOMPARE(change.outcome(), Merger::Change::Outcome::SameTimestampConflict);
        QVERIFY(!change.tickedByDefault());
    }

    // Not ticked: yours kept
    {
        const auto changes = Merger(dbSource.data(), dbDestination.data()).merge();
        QCOMPARE(changes, preview);
        QCOMPARE(clubs->notes(), QString("Thursdays"));
        QCOMPARE(root->findEntryByUuid(printerUuid)->password(), QString("printer-A"));
    }

    // Ticked: incoming taken, your version in the history
    QHash<Merger::Change::Key, bool> selection;
    selection.insert({clubs->uuid(), Type::Modified, true}, true);
    selection.insert({printerUuid, Type::Modified, false}, true);
    Merger merger(dbSource.data(), dbDestination.data());
    merger.setSelection(selection);
    const auto changes = merger.merge();
    QCOMPARE(changes, preview);
    QCOMPARE(clubs->notes(), QString("Tuesdays"));
    auto* printerAfter = root->findEntryByUuid(printerUuid);
    QCOMPARE(printerAfter->password(), QString("printer-B"));
    QCOMPARE(printerAfter->historyItems().size(), 1);
    QCOMPARE(printerAfter->historyItems().first()->password(), QString("printer-A"));
}

void TestMerge::testResolveConflictExisting()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    // sanity check
    QPointer<Group> groupSourceInitial = dbSource->rootGroup()->findChildByName("group1");
    QVERIFY(groupSourceInitial != nullptr);
    QCOMPARE(groupSourceInitial->entries().size(), 2);

    QPointer<Group> groupDestinationInitial = dbDestination->rootGroup()->findChildByName("group1");
    QVERIFY(groupDestinationInitial != nullptr);
    QCOMPARE(groupSourceInitial->entries().size(), 2);

    QPointer<Entry> entrySourceInitial = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entrySourceInitial != nullptr);
    QVERIFY(entrySourceInitial->group() == groupSourceInitial);

    const TimeInfo entrySourceInitialTimeInfo = entrySourceInitial->timeInfo();
    const TimeInfo groupSourceInitialTimeInfo = groupSourceInitial->timeInfo();
    const TimeInfo groupDestinationInitialTimeInfo = groupDestinationInitial->timeInfo();

    // Make sure the two changes have a different timestamp.
    m_clock->advanceSecond(1);
    // make this entry older than in destination db
    entrySourceInitial->beginUpdate();
    entrySourceInitial->setPassword("password1");
    entrySourceInitial->endUpdate();

    const TimeInfo entrySourceUpdatedOlderTimeInfo = entrySourceInitial->timeInfo();
    const TimeInfo groupSourceUpdatedOlderTimeInfo = groupSourceInitial->timeInfo();

    QPointer<Group> groupDestinationUpdated = dbDestination->rootGroup()->findChildByName("group1");
    QVERIFY(groupDestinationUpdated != nullptr);
    QCOMPARE(groupDestinationUpdated->entries().size(), 2);
    QPointer<Entry> entryDestinationUpdated = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationUpdated != nullptr);
    QVERIFY(entryDestinationUpdated->group() == groupDestinationUpdated);

    // Make sure the two changes have a different timestamp.
    m_clock->advanceSecond(1);
    // make this entry newer than in source db
    entryDestinationUpdated->beginUpdate();
    entryDestinationUpdated->setPassword("password2");
    entryDestinationUpdated->endUpdate();

    const TimeInfo entryDestinationUpdatedNewerTimeInfo = entryDestinationUpdated->timeInfo();
    const TimeInfo groupDestinationUpdatedNewerTimeInfo = groupDestinationUpdated->timeInfo();
    QVERIFY(entrySourceUpdatedOlderTimeInfo != entrySourceInitialTimeInfo);
    QVERIFY(entrySourceUpdatedOlderTimeInfo != entryDestinationUpdatedNewerTimeInfo);
    QVERIFY(groupSourceInitialTimeInfo == groupSourceUpdatedOlderTimeInfo);
    QVERIFY(groupDestinationInitialTimeInfo == groupDestinationUpdatedNewerTimeInfo);
    QVERIFY(groupSourceInitialTimeInfo == groupDestinationInitialTimeInfo);

    // Make sure the merge changes have a different timestamp.
    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    // sanity check
    QPointer<Group> groupDestinationMerged = dbDestination->rootGroup()->findChildByName("group1");
    QVERIFY(groupDestinationMerged != nullptr);
    QCOMPARE(groupDestinationMerged->entries().size(), 2);
    QCOMPARE(groupDestinationMerged->timeInfo(), groupDestinationUpdatedNewerTimeInfo);

    QPointer<Entry> entryDestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationMerged != nullptr);
    QCOMPARE(entryDestinationMerged->password(), QString("password2"));
    QCOMPARE(entryDestinationMerged->timeInfo(), entryDestinationUpdatedNewerTimeInfo);

    // When updating an entry, it should not end up in the
    // deleted objects.
    for (DeletedObject deletedObject : dbDestination->deletedObjects()) {
        QVERIFY(deletedObject.uuid != entryDestinationMerged->uuid());
    }
}

void TestMerge::testResolveConflictTemplate(
    int mergeMode,
    std::function<void(Database*, const QMap<const char*, QDateTime>&)> verification)
{
    QMap<const char*, QDateTime> timestamps;
    timestamps["initialTime"] = m_clock->currentDateTimeUtc();
    QScopedPointer<Database> dbDestination(createTestDatabase());

    auto deletedEntry1 = new Entry();
    deletedEntry1->setUuid(QUuid::createUuid());

    deletedEntry1->beginUpdate();
    deletedEntry1->setGroup(dbDestination->rootGroup());
    deletedEntry1->setTitle("deletedDestination");
    deletedEntry1->endUpdate();

    auto deletedEntry2 = new Entry();
    deletedEntry2->setUuid(QUuid::createUuid());

    deletedEntry2->beginUpdate();
    deletedEntry2->setGroup(dbDestination->rootGroup());
    deletedEntry2->setTitle("deletedSource");
    deletedEntry2->endUpdate();

    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneIncludeHistory, Group::CloneIncludeEntries));

    timestamps["oldestCommonHistoryTime"] = m_clock->currentDateTimeUtc();

    // sanity check
    QCOMPARE(dbDestination->rootGroup()->children().at(0)->entries().size(), 2);
    QCOMPARE(dbDestination->rootGroup()->children().at(0)->entries().at(0)->historyItems().count(), 1);
    QCOMPARE(dbDestination->rootGroup()->children().at(0)->entries().at(1)->historyItems().count(), 1);
    QCOMPARE(dbSource->rootGroup()->children().at(0)->entries().size(), 2);
    QCOMPARE(dbSource->rootGroup()->children().at(0)->entries().at(0)->historyItems().count(), 1);
    QCOMPARE(dbSource->rootGroup()->children().at(0)->entries().at(1)->historyItems().count(), 1);

    // simulate some work in the dbs (manipulate the history)
    QPointer<Entry> destinationEntry1 = dbDestination->rootGroup()->children().at(0)->entries().at(0);
    QPointer<Entry> destinationEntry2 = dbDestination->rootGroup()->children().at(0)->entries().at(1);
    QPointer<Entry> sourceEntry1 = dbSource->rootGroup()->children().at(0)->entries().at(0);
    QPointer<Entry> sourceEntry2 = dbSource->rootGroup()->children().at(0)->entries().at(1);

    timestamps["newestCommonHistoryTime"] = m_clock->advanceMinute(1);

    destinationEntry1->beginUpdate();
    destinationEntry1->setNotes("1 Common");
    destinationEntry1->endUpdate();
    destinationEntry2->beginUpdate();
    destinationEntry2->setNotes("1 Common");
    destinationEntry2->endUpdate();
    sourceEntry1->beginUpdate();
    sourceEntry1->setNotes("1 Common");
    sourceEntry1->endUpdate();
    sourceEntry2->beginUpdate();
    sourceEntry2->setNotes("1 Common");
    sourceEntry2->endUpdate();

    timestamps["oldestDivergingHistoryTime"] = m_clock->advanceSecond(1);

    destinationEntry2->beginUpdate();
    destinationEntry2->setNotes("2 Destination");
    destinationEntry2->endUpdate();
    sourceEntry1->beginUpdate();
    sourceEntry1->setNotes("2 Source");
    sourceEntry1->endUpdate();

    timestamps["newestDivergingHistoryTime"] = m_clock->advanceHour(1);

    destinationEntry1->beginUpdate();
    destinationEntry1->setNotes("3 Destination");
    destinationEntry1->endUpdate();
    sourceEntry2->beginUpdate();
    sourceEntry2->setNotes("3 Source");
    sourceEntry2->endUpdate();

    // sanity check
    QCOMPARE(dbDestination->rootGroup()->children().at(0)->entries().at(0)->historyItems().count(), 3);
    QCOMPARE(dbDestination->rootGroup()->children().at(0)->entries().at(1)->historyItems().count(), 3);
    QCOMPARE(dbSource->rootGroup()->children().at(0)->entries().at(0)->historyItems().count(), 3);
    QCOMPARE(dbSource->rootGroup()->children().at(0)->entries().at(1)->historyItems().count(), 3);

    m_clock->advanceMinute(1);

    QPointer<Entry> deletedEntryDestination = dbDestination->rootGroup()->findEntryByPath("deletedDestination");
    dbDestination->recycleEntry(deletedEntryDestination);
    QPointer<Entry> deletedEntrySource = dbSource->rootGroup()->findEntryByPath("deletedSource");
    dbSource->recycleEntry(deletedEntrySource);

    m_clock->advanceMinute(1);

    auto destinationEntrySingle = new Entry();
    destinationEntrySingle->setUuid(QUuid::createUuid());

    destinationEntrySingle->beginUpdate();
    destinationEntrySingle->setGroup(dbDestination->rootGroup()->children().at(1));
    destinationEntrySingle->setTitle("entryDestination");
    destinationEntrySingle->endUpdate();

    auto sourceEntrySingle = new Entry();
    sourceEntrySingle->setUuid(QUuid::createUuid());

    sourceEntrySingle->beginUpdate();
    sourceEntrySingle->setGroup(dbSource->rootGroup()->children().at(1));
    sourceEntrySingle->setTitle("entrySource");
    sourceEntrySingle->endUpdate();

    dbDestination->rootGroup()->setMergeMode(static_cast<Group::MergeMode>(mergeMode));

    // Make sure the merge changes have a different timestamp.
    timestamps["mergeTime"] = m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QPointer<Group> mergedRootGroup = dbDestination->rootGroup();
    QCOMPARE(mergedRootGroup->entries().size(), 0);
    // Both databases contain their own generated recycleBin - just one is considered a real recycleBin, the other
    // exists as normal group, therefore only one entry is considered deleted
    QCOMPARE(dbDestination->metadata()->recycleBin()->entries().size(), 1);
    QPointer<Group> mergedGroup1 = mergedRootGroup->children().at(0);
    QPointer<Group> mergedGroup2 = mergedRootGroup->children().at(1);
    QVERIFY(mergedGroup1);
    QVERIFY(mergedGroup2);
    QCOMPARE(mergedGroup2->entries().size(), 2);
    QVERIFY(mergedGroup1->entries().at(0));
    QVERIFY(mergedGroup1->entries().at(1));

    verification(dbDestination.data(), timestamps);

    QVERIFY(dbDestination->rootGroup()->findEntryByPath("entryDestination"));
    QVERIFY(dbDestination->rootGroup()->findEntryByPath("entrySource"));
}

void TestMerge::testDeletionConflictTemplate(int mergeMode,
                                             std::function<void(Database*, const QMap<QString, QUuid>&)> verification)
{
    QMap<QString, QUuid> identifiers;
    m_clock->currentDateTimeUtc();
    QScopedPointer<Database> dbDestination(createTestDatabase());

    // scenarios:
    //   entry directly deleted in source before updated in target
    //   entry directly deleted in source after updated in target
    //   entry directly deleted in target before updated in source
    //   entry directly deleted in target after updated in source

    //   entry indirectly deleted in source before updated in target
    //   entry indirectly deleted in source after updated in target
    //   entry indirectly deleted in target before updated in source
    //   entry indirectly deleted in target after updated in source

    auto createGroup = [&](const char* name, Group* parent) {
        auto group = new Group();
        group->setUuid(QUuid::createUuid());
        group->setName(name);
        group->setParent(parent, 0);
        identifiers[group->name()] = group->uuid();
        return group;
    };
    auto createEntry = [&](const char* title, Group* parent) {
        auto entry = new Entry();
        entry->setUuid(QUuid::createUuid());
        entry->setTitle(title);
        entry->setGroup(parent);
        identifiers[entry->title()] = entry->uuid();
        return entry;
    };
    auto changeEntry = [](Entry* entry) {
        entry->beginUpdate();
        entry->setNotes("Change");
        entry->endUpdate();
    };

    Group* directlyDeletedEntryGroup = createGroup("DirectlyDeletedEntries", dbDestination->rootGroup());
    createEntry("EntryDeletedInSourceBeforeChangedInTarget", directlyDeletedEntryGroup);
    createEntry("EntryDeletedInSourceAfterChangedInTarget", directlyDeletedEntryGroup);
    createEntry("EntryDeletedInTargetBeforeChangedInSource", directlyDeletedEntryGroup);
    createEntry("EntryDeletedInTargetAfterChangedInSource", directlyDeletedEntryGroup);

    Group* groupDeletedInSourceBeforeEntryUpdatedInTarget =
        createGroup("GroupDeletedInSourceBeforeEntryUpdatedInTarget", dbDestination->rootGroup());
    createEntry("EntryDeletedInSourceBeforeEntryUpdatedInTarget", groupDeletedInSourceBeforeEntryUpdatedInTarget);

    Group* groupDeletedInSourceAfterEntryUpdatedInTarget =
        createGroup("GroupDeletedInSourceAfterEntryUpdatedInTarget", dbDestination->rootGroup());
    createEntry("EntryDeletedInSourceAfterEntryUpdatedInTarget", groupDeletedInSourceAfterEntryUpdatedInTarget);

    Group* groupDeletedInTargetBeforeEntryUpdatedInSource =
        createGroup("GroupDeletedInTargetBeforeEntryUpdatedInSource", dbDestination->rootGroup());
    createEntry("EntryDeletedInTargetBeforeEntryUpdatedInSource", groupDeletedInTargetBeforeEntryUpdatedInSource);

    Group* groupDeletedInTargetAfterEntryUpdatedInSource =
        createGroup("GroupDeletedInTargetAfterEntryUpdatedInSource", dbDestination->rootGroup());
    createEntry("EntryDeletedInTargetAfterEntryUpdatedInSource", groupDeletedInTargetAfterEntryUpdatedInSource);

    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneIncludeHistory, Group::CloneIncludeEntries));

    QPointer<Entry> sourceEntryDeletedInSourceBeforeChangedInTarget =
        dbSource->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInSourceBeforeChangedInTarget"]);
    QPointer<Entry> targetEntryDeletedInSourceBeforeChangedInTarget =
        dbDestination->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInSourceBeforeChangedInTarget"]);

    QPointer<Entry> sourceEntryDeletedInSourceAfterChangedInTarget =
        dbSource->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInSourceAfterChangedInTarget"]);
    QPointer<Entry> targetEntryDeletedInSourceAfterChangedInTarget =
        dbDestination->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInSourceAfterChangedInTarget"]);

    QPointer<Entry> sourceEntryDeletedInTargetBeforeChangedInSource =
        dbSource->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInTargetBeforeChangedInSource"]);
    QPointer<Entry> targetEntryDeletedInTargetBeforeChangedInSource =
        dbDestination->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInTargetBeforeChangedInSource"]);

    QPointer<Entry> sourceEntryDeletedInTargetAfterChangedInSource =
        dbSource->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInTargetAfterChangedInSource"]);
    QPointer<Entry> targetEntryDeletedInTargetAfterChangedInSource =
        dbDestination->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInTargetAfterChangedInSource"]);

    QPointer<Group> sourceGroupDeletedInSourceBeforeEntryUpdatedInTarget =
        dbSource->rootGroup()->findGroupByUuid(identifiers["GroupDeletedInSourceBeforeEntryUpdatedInTarget"]);
    QPointer<Entry> targetEntryDeletedInSourceBeforeEntryUpdatedInTarget =
        dbDestination->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInSourceBeforeEntryUpdatedInTarget"]);

    QPointer<Group> sourceGroupDeletedInSourceAfterEntryUpdatedInTarget =
        dbSource->rootGroup()->findGroupByUuid(identifiers["GroupDeletedInSourceAfterEntryUpdatedInTarget"]);
    QPointer<Entry> targetEntryDeletedInSourceAfterEntryUpdatedInTarget =
        dbDestination->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInSourceAfterEntryUpdatedInTarget"]);

    QPointer<Group> targetGroupDeletedInTargetBeforeEntryUpdatedInSource =
        dbDestination->rootGroup()->findGroupByUuid(identifiers["GroupDeletedInTargetBeforeEntryUpdatedInSource"]);
    QPointer<Entry> sourceEntryDeletedInTargetBeforeEntryUpdatedInSource =
        dbSource->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInTargetBeforeEntryUpdatedInSource"]);

    QPointer<Group> targetGroupDeletedInTargetAfterEntryUpdatedInSource =
        dbDestination->rootGroup()->findGroupByUuid(identifiers["GroupDeletedInTargetAfterEntryUpdatedInSource"]);
    QPointer<Entry> sourceEntryDeletedInTargetAfterEntryUpdatedInSource =
        dbSource->rootGroup()->findEntryByUuid(identifiers["EntryDeletedInTargetAfterEntryUpdatedInSource"]);

    // simulate some work in the dbs (manipulate the history)
    m_clock->advanceMinute(1);

    delete sourceEntryDeletedInSourceBeforeChangedInTarget.data();
    changeEntry(targetEntryDeletedInSourceAfterChangedInTarget);
    delete targetEntryDeletedInTargetBeforeChangedInSource.data();
    changeEntry(sourceEntryDeletedInTargetAfterChangedInSource);

    delete sourceGroupDeletedInSourceBeforeEntryUpdatedInTarget.data();
    changeEntry(targetEntryDeletedInSourceAfterEntryUpdatedInTarget);
    delete targetGroupDeletedInTargetBeforeEntryUpdatedInSource.data();
    changeEntry(sourceEntryDeletedInTargetAfterEntryUpdatedInSource);

    m_clock->advanceMinute(1);

    changeEntry(targetEntryDeletedInSourceBeforeChangedInTarget);
    delete sourceEntryDeletedInSourceAfterChangedInTarget.data();
    changeEntry(sourceEntryDeletedInTargetBeforeChangedInSource);
    delete targetEntryDeletedInTargetAfterChangedInSource.data();

    changeEntry(targetEntryDeletedInSourceBeforeEntryUpdatedInTarget);
    delete sourceGroupDeletedInSourceAfterEntryUpdatedInTarget.data();
    changeEntry(sourceEntryDeletedInTargetBeforeEntryUpdatedInSource);
    delete targetGroupDeletedInTargetAfterEntryUpdatedInSource.data();
    m_clock->advanceMinute(1);

    dbDestination->rootGroup()->setMergeMode(static_cast<Group::MergeMode>(mergeMode));

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    verification(dbDestination.data(), identifiers);
}

void TestMerge::assertDeletionNewerOnly(Database* db, const QMap<QString, QUuid>& identifiers)
{
    QPointer<Group> mergedRootGroup = db->rootGroup();
    // newer change in target prevents deletion
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInSourceBeforeChangedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["EntryDeletedInSourceBeforeChangedInTarget"]));
    // newer deletion in source forces deletion
    QVERIFY(!mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInSourceAfterChangedInTarget"]));
    QVERIFY(db->containsDeletedObject(identifiers["EntryDeletedInSourceAfterChangedInTarget"]));
    // newer change in source prevents deletion
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInTargetBeforeChangedInSource"]));
    QVERIFY(!db->containsDeletedObject(identifiers["EntryDeletedInTargetBeforeChangedInSource"]));
    // newer deletion in target forces deletion
    QVERIFY(!mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInTargetAfterChangedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["EntryDeletedInTargetAfterChangedInSource"]));
    // newer change in target prevents deletion
    QVERIFY(mergedRootGroup->findGroupByUuid(identifiers["GroupDeletedInSourceBeforeEntryUpdatedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["GroupDeletedInSourceBeforeEntryUpdatedInTarget"]));
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInSourceBeforeEntryUpdatedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["EntryDeletedInSourceBeforeEntryUpdatedInTarget"]));
    // newer deletion in source forces deletion
    QVERIFY(!mergedRootGroup->findGroupByUuid(identifiers["GroupDeletedInSourceAfterEntryUpdatedInTarget"]));
    QVERIFY(db->containsDeletedObject(identifiers["GroupDeletedInSourceAfterEntryUpdatedInTarget"]));
    QVERIFY(!mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInSourceAfterEntryUpdatedInTarget"]));
    QVERIFY(db->containsDeletedObject(identifiers["EntryDeletedInSourceAfterEntryUpdatedInTarget"]));
    // newer change in source prevents deletion
    QVERIFY(mergedRootGroup->findGroupByUuid(identifiers["GroupDeletedInTargetBeforeEntryUpdatedInSource"]));
    QVERIFY(!db->containsDeletedObject(identifiers["GroupDeletedInTargetBeforeEntryUpdatedInSource"]));
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInTargetBeforeEntryUpdatedInSource"]));
    QVERIFY(!db->containsDeletedObject(identifiers["EntryDeletedInTargetBeforeEntryUpdatedInSource"]));
    // newer deletion in target forces deletion
    QVERIFY(!mergedRootGroup->findGroupByUuid(identifiers["GroupDeletedInTargetAfterEntryUpdatedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["GroupDeletedInTargetAfterEntryUpdatedInSource"]));
    QVERIFY(!mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInTargetAfterEntryUpdatedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["EntryDeletedInTargetAfterEntryUpdatedInSource"]));
}

void TestMerge::assertDeletionLocalOnly(Database* db, const QMap<QString, QUuid>& identifiers)
{
    QPointer<Group> mergedRootGroup = db->rootGroup();

    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInSourceBeforeChangedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["EntryDeletedInSourceBeforeChangedInTarget"]));

    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInSourceAfterChangedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["EntryDeletedInSourceAfterChangedInTarget"]));

    // Uuids in db and deletedObjects is intended according to KeePass #1752
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInTargetBeforeChangedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["EntryDeletedInTargetBeforeChangedInSource"]));

    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInTargetAfterChangedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["EntryDeletedInTargetAfterChangedInSource"]));

    QVERIFY(mergedRootGroup->findGroupByUuid(identifiers["GroupDeletedInSourceBeforeEntryUpdatedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["GroupDeletedInSourceBeforeEntryUpdatedInTarget"]));
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInSourceBeforeEntryUpdatedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["EntryDeletedInSourceBeforeEntryUpdatedInTarget"]));

    QVERIFY(mergedRootGroup->findGroupByUuid(identifiers["GroupDeletedInSourceAfterEntryUpdatedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["GroupDeletedInSourceAfterEntryUpdatedInTarget"]));
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInSourceAfterEntryUpdatedInTarget"]));
    QVERIFY(!db->containsDeletedObject(identifiers["EntryDeletedInSourceAfterEntryUpdatedInTarget"]));

    QVERIFY(mergedRootGroup->findGroupByUuid(identifiers["GroupDeletedInTargetBeforeEntryUpdatedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["GroupDeletedInTargetBeforeEntryUpdatedInSource"]));
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInTargetBeforeEntryUpdatedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["EntryDeletedInTargetBeforeEntryUpdatedInSource"]));

    QVERIFY(mergedRootGroup->findGroupByUuid(identifiers["GroupDeletedInTargetAfterEntryUpdatedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["GroupDeletedInTargetAfterEntryUpdatedInSource"]));
    QVERIFY(mergedRootGroup->findEntryByUuid(identifiers["EntryDeletedInTargetAfterEntryUpdatedInSource"]));
    QVERIFY(db->containsDeletedObject(identifiers["EntryDeletedInTargetAfterEntryUpdatedInSource"]));
}

void TestMerge::assertUpdateMergedEntry1(Entry* mergedEntry1, const QMap<const char*, QDateTime>& timestamps)
{
    QCOMPARE(mergedEntry1->historyItems().count(), 4);
    QCOMPARE(mergedEntry1->historyItems().at(0)->notes(), QString(""));
    QCOMPARE(mergedEntry1->historyItems().at(0)->timeInfo().lastModificationTime(), timestamps["initialTime"]);
    QCOMPARE(mergedEntry1->historyItems().at(1)->notes(), QString(""));
    QCOMPARE(mergedEntry1->historyItems().at(1)->timeInfo().lastModificationTime(),
             timestamps["oldestCommonHistoryTime"]);
    QCOMPARE(mergedEntry1->historyItems().at(2)->notes(), QString("1 Common"));
    QCOMPARE(mergedEntry1->historyItems().at(2)->timeInfo().lastModificationTime(),
             timestamps["newestCommonHistoryTime"]);
    QCOMPARE(mergedEntry1->historyItems().at(3)->notes(), QString("2 Source"));
    QCOMPARE(mergedEntry1->historyItems().at(3)->timeInfo().lastModificationTime(),
             timestamps["oldestDivergingHistoryTime"]);
    QCOMPARE(mergedEntry1->notes(), QString("3 Destination"));
    QCOMPARE(mergedEntry1->timeInfo().lastModificationTime(), timestamps["newestDivergingHistoryTime"]);
}

void TestMerge::assertUpdateReappliedEntry2(Entry* mergedEntry2, const QMap<const char*, QDateTime>& timestamps)
{
    QCOMPARE(mergedEntry2->historyItems().count(), 5);
    QCOMPARE(mergedEntry2->historyItems().at(0)->notes(), QString(""));
    QCOMPARE(mergedEntry2->historyItems().at(0)->timeInfo().lastModificationTime(), timestamps["initialTime"]);
    QCOMPARE(mergedEntry2->historyItems().at(1)->notes(), QString(""));
    QCOMPARE(mergedEntry2->historyItems().at(1)->timeInfo().lastModificationTime(),
             timestamps["oldestCommonHistoryTime"]);
    QCOMPARE(mergedEntry2->historyItems().at(2)->notes(), QString("1 Common"));
    QCOMPARE(mergedEntry2->historyItems().at(2)->timeInfo().lastModificationTime(),
             timestamps["newestCommonHistoryTime"]);
    QCOMPARE(mergedEntry2->historyItems().at(3)->notes(), QString("2 Destination"));
    QCOMPARE(mergedEntry2->historyItems().at(3)->timeInfo().lastModificationTime(),
             timestamps["oldestDivergingHistoryTime"]);
    QCOMPARE(mergedEntry2->historyItems().at(4)->notes(), QString("3 Source"));
    QCOMPARE(mergedEntry2->historyItems().at(4)->timeInfo().lastModificationTime(),
             timestamps["newestDivergingHistoryTime"]);
    QCOMPARE(mergedEntry2->notes(), QString("2 Destination"));
    QCOMPARE(mergedEntry2->timeInfo().lastModificationTime(), timestamps["mergeTime"]);
}

void TestMerge::assertUpdateReappliedEntry1(Entry* mergedEntry1, const QMap<const char*, QDateTime>& timestamps)
{
    QCOMPARE(mergedEntry1->historyItems().count(), 5);
    QCOMPARE(mergedEntry1->historyItems().at(0)->notes(), QString(""));
    QCOMPARE(mergedEntry1->historyItems().at(0)->timeInfo().lastModificationTime(), timestamps["initialTime"]);
    QCOMPARE(mergedEntry1->historyItems().at(1)->notes(), QString(""));
    QCOMPARE(mergedEntry1->historyItems().at(1)->timeInfo().lastModificationTime(),
             timestamps["oldestCommonHistoryTime"]);
    QCOMPARE(mergedEntry1->historyItems().at(2)->notes(), QString("1 Common"));
    QCOMPARE(mergedEntry1->historyItems().at(2)->timeInfo().lastModificationTime(),
             timestamps["newestCommonHistoryTime"]);
    QCOMPARE(mergedEntry1->historyItems().at(3)->notes(), QString("2 Source"));
    QCOMPARE(mergedEntry1->historyItems().at(3)->timeInfo().lastModificationTime(),
             timestamps["oldestDivergingHistoryTime"]);
    QCOMPARE(mergedEntry1->historyItems().at(4)->notes(), QString("3 Destination"));
    QCOMPARE(mergedEntry1->historyItems().at(4)->timeInfo().lastModificationTime(),
             timestamps["newestDivergingHistoryTime"]);
    QCOMPARE(mergedEntry1->notes(), QString("2 Source"));
    QCOMPARE(mergedEntry1->timeInfo().lastModificationTime(), timestamps["mergeTime"]);
}

void TestMerge::assertUpdateMergedEntry2(Entry* mergedEntry2, const QMap<const char*, QDateTime>& timestamps)
{
    QCOMPARE(mergedEntry2->historyItems().count(), 4);
    QCOMPARE(mergedEntry2->historyItems().at(0)->notes(), QString(""));
    QCOMPARE(mergedEntry2->historyItems().at(0)->timeInfo().lastModificationTime(), timestamps["initialTime"]);
    QCOMPARE(mergedEntry2->historyItems().at(1)->notes(), QString(""));
    QCOMPARE(mergedEntry2->historyItems().at(1)->timeInfo().lastModificationTime(),
             timestamps["oldestCommonHistoryTime"]);
    QCOMPARE(mergedEntry2->historyItems().at(2)->notes(), QString("1 Common"));
    QCOMPARE(mergedEntry2->historyItems().at(2)->timeInfo().lastModificationTime(),
             timestamps["newestCommonHistoryTime"]);
    QCOMPARE(mergedEntry2->historyItems().at(3)->notes(), QString("2 Destination"));
    QCOMPARE(mergedEntry2->historyItems().at(3)->timeInfo().lastModificationTime(),
             timestamps["oldestDivergingHistoryTime"]);
    QCOMPARE(mergedEntry2->notes(), QString("3 Source"));
    QCOMPARE(mergedEntry2->timeInfo().lastModificationTime(), timestamps["newestDivergingHistoryTime"]);
}

void TestMerge::testDeletionConflictEntry_Synchronized()
{
    testDeletionConflictTemplate(Group::Synchronize, &TestMerge::assertDeletionNewerOnly);
}

void TestMerge::testDeletionConflictEntry_KeepNewer()
{
    testDeletionConflictTemplate(Group::KeepNewer, &TestMerge::assertDeletionLocalOnly);
}

/**
 * Tests the KeepNewer mode concerning history.
 */
void TestMerge::testResolveConflictEntry_Synchronize()
{
    testResolveConflictTemplate(Group::Synchronize, [](Database* db, const QMap<const char*, QDateTime>& timestamps) {
        QPointer<Group> mergedRootGroup = db->rootGroup();
        QPointer<Group> mergedGroup1 = mergedRootGroup->children().at(0);
        TestMerge::assertUpdateMergedEntry1(mergedGroup1->entries().at(0), timestamps);
        TestMerge::assertUpdateMergedEntry2(mergedGroup1->entries().at(1), timestamps);
    });
}

void TestMerge::testResolveConflictEntry_KeepNewer()
{
    testResolveConflictTemplate(Group::KeepNewer, [](Database* db, const QMap<const char*, QDateTime>& timestamps) {
        QPointer<Group> mergedRootGroup = db->rootGroup();
        QPointer<Group> mergedGroup1 = mergedRootGroup->children().at(0);
        TestMerge::assertUpdateMergedEntry1(mergedGroup1->entries().at(0), timestamps);
        TestMerge::assertUpdateMergedEntry2(mergedGroup1->entries().at(1), timestamps);
    });
}

/**
 * The location of an entry should be updated in the
 * destination database.
 */
void TestMerge::testMoveEntry()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    QPointer<Entry> entrySourceInitial = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entrySourceInitial != nullptr);

    QPointer<Group> groupSourceInitial = dbSource->rootGroup()->findChildByName("group2");
    QVERIFY(groupSourceInitial != nullptr);

    // Make sure the two changes have a different timestamp.
    m_clock->advanceSecond(1);

    entrySourceInitial->setGroup(groupSourceInitial);
    QCOMPARE(entrySourceInitial->group()->name(), QString("group2"));

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QPointer<Entry> entryDestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationMerged != nullptr);
    QCOMPARE(entryDestinationMerged->group()->name(), QString("group2"));
    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);
}

/**
 * The location of an entry should be updated in the
 * destination database, but changes from the destination
 * database should be preserved.
 */
void TestMerge::testMoveEntryPreserveChanges()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    QPointer<Entry> entrySourceInitial = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entrySourceInitial != nullptr);

    QPointer<Group> group2Source = dbSource->rootGroup()->findChildByName("group2");
    QVERIFY(group2Source != nullptr);

    m_clock->advanceSecond(1);

    entrySourceInitial->setGroup(group2Source);
    QCOMPARE(entrySourceInitial->group()->name(), QString("group2"));

    QPointer<Entry> entryDestinationInitial = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationInitial != nullptr);

    m_clock->advanceSecond(1);

    entryDestinationInitial->beginUpdate();
    entryDestinationInitial->setPassword("password");
    entryDestinationInitial->endUpdate();

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QPointer<Entry> entryDestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationMerged != nullptr);
    QCOMPARE(entryDestinationMerged->group()->name(), QString("group2"));
    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);
    QCOMPARE(entryDestinationMerged->password(), QString("password"));
}

void TestMerge::testCreateNewGroups()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    m_clock->advanceSecond(1);

    auto groupSourceCreated = new Group();
    groupSourceCreated->setName("group3");
    groupSourceCreated->setUuid(QUuid::createUuid());
    groupSourceCreated->setParent(dbSource->rootGroup());

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QPointer<Group> groupDestinationMerged = dbDestination->rootGroup()->findChildByName("group3");
    QVERIFY(groupDestinationMerged != nullptr);
    QCOMPARE(groupDestinationMerged->name(), QString("group3"));
}

void TestMerge::testMoveEntryIntoNewGroup()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    m_clock->advanceSecond(1);

    auto groupSourceCreated = new Group();
    groupSourceCreated->setName("group3");
    groupSourceCreated->setUuid(QUuid::createUuid());
    groupSourceCreated->setParent(dbSource->rootGroup());

    QPointer<Entry> entrySourceMoved = dbSource->rootGroup()->findEntryByPath("entry1");
    entrySourceMoved->setGroup(groupSourceCreated);

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);

    QPointer<Group> groupDestinationMerged = dbDestination->rootGroup()->findChildByName("group3");
    QVERIFY(groupDestinationMerged != nullptr);
    QCOMPARE(groupDestinationMerged->name(), QString("group3"));
    QCOMPARE(groupDestinationMerged->entries().size(), 1);

    QPointer<Entry> entryDestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationMerged != nullptr);
    QCOMPARE(entryDestinationMerged->group()->name(), QString("group3"));
}

/**
 * Even though the entries' locations are no longer
 * the same, we will keep associating them.
 */
void TestMerge::testUpdateEntryDifferentLocation()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    auto groupDestinationCreated = new Group();
    groupDestinationCreated->setName("group3");
    groupDestinationCreated->setUuid(QUuid::createUuid());
    groupDestinationCreated->setParent(dbDestination->rootGroup());

    m_clock->advanceSecond(1);

    QPointer<Entry> entryDestinationMoved = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationMoved != nullptr);
    entryDestinationMoved->setGroup(groupDestinationCreated);
    QUuid uuidBeforeSyncing = entryDestinationMoved->uuid();
    QDateTime destinationLocationChanged = entryDestinationMoved->timeInfo().locationChanged();

    // Change the entry in the source db.
    m_clock->advanceSecond(1);

    QPointer<Entry> entrySourceMoved = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entrySourceMoved != nullptr);
    entrySourceMoved->beginUpdate();
    entrySourceMoved->setUsername("username");
    entrySourceMoved->endUpdate();
    QDateTime sourceLocationChanged = entrySourceMoved->timeInfo().locationChanged();

    QVERIFY(destinationLocationChanged > sourceLocationChanged);

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);

    QPointer<Entry> entryDestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entryDestinationMerged != nullptr);
    QVERIFY(entryDestinationMerged->group() != nullptr);
    QCOMPARE(entryDestinationMerged->username(), QString("username"));
    QCOMPARE(entryDestinationMerged->group()->name(), QString("group3"));
    QCOMPARE(uuidBeforeSyncing, entryDestinationMerged->uuid());
    // default merge strategy is KeepNewer - therefore the older location is used!
    QCOMPARE(entryDestinationMerged->timeInfo().locationChanged(), sourceLocationChanged);
}

/**
 * Groups should be updated using the uuids.
 */
void TestMerge::testUpdateGroup()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    m_clock->advanceSecond(1);

    QPointer<Group> groupSourceInitial = dbSource->rootGroup()->findChildByName("group2");
    groupSourceInitial->setName("group2 renamed");
    groupSourceInitial->setNotes("updated notes");
    QUuid customIconId = QUuid::createUuid();
    dbSource->metadata()->addCustomIcon(customIconId, QString("custom icon").toLocal8Bit());
    groupSourceInitial->setIcon(customIconId);

    QPointer<Entry> entrySourceInitial = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entrySourceInitial != nullptr);
    entrySourceInitial->setGroup(groupSourceInitial);
    entrySourceInitial->setTitle("entry1 renamed");
    QUuid uuidBeforeSyncing = entrySourceInitial->uuid();

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);

    QPointer<Entry> entryDestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1 renamed");
    QVERIFY(entryDestinationMerged != nullptr);
    QVERIFY(entryDestinationMerged->group() != nullptr);
    QCOMPARE(entryDestinationMerged->group()->name(), QString("group2 renamed"));
    QCOMPARE(uuidBeforeSyncing, entryDestinationMerged->uuid());

    QPointer<Group> groupMerged = dbDestination->rootGroup()->findChildByName("group2 renamed");
    QCOMPARE(groupMerged->notes(), QString("updated notes"));
    QCOMPARE(groupMerged->iconUuid(), customIconId);
}

void TestMerge::testUpdateGroupLocation()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    auto group3DestinationCreated = new Group();
    QUuid group3Uuid = QUuid::createUuid();
    group3DestinationCreated->setUuid(group3Uuid);
    group3DestinationCreated->setName("group3");
    group3DestinationCreated->setParent(dbDestination->rootGroup()->findChildByName("group1"));

    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    // Sanity check
    QPointer<Group> group3SourceInitial = dbSource->rootGroup()->findGroupByUuid(group3Uuid);
    QVERIFY(group3DestinationCreated != nullptr);

    QDateTime initialLocationChanged = group3SourceInitial->timeInfo().locationChanged();

    m_clock->advanceSecond(1);

    QPointer<Group> group3SourceMoved = dbSource->rootGroup()->findGroupByUuid(group3Uuid);
    QVERIFY(group3SourceMoved != nullptr);
    group3SourceMoved->setParent(dbSource->rootGroup()->findChildByName("group2"));

    QDateTime movedLocationChanged = group3SourceMoved->timeInfo().locationChanged();
    QVERIFY(initialLocationChanged < movedLocationChanged);

    m_clock->advanceSecond(1);

    Merger merger1(dbSource.data(), dbDestination.data());
    merger1.merge();

    QPointer<Group> group3DestinationMerged1 = dbDestination->rootGroup()->findGroupByUuid(group3Uuid);
    QVERIFY(group3DestinationMerged1 != nullptr);
    QCOMPARE(group3DestinationMerged1->parent(), dbDestination->rootGroup()->findChildByName("group2"));
    QCOMPARE(group3DestinationMerged1->timeInfo().locationChanged(), movedLocationChanged);

    m_clock->advanceSecond(1);

    Merger merger2(dbSource.data(), dbDestination.data());
    merger2.merge();

    QPointer<Group> group3DestinationMerged2 = dbDestination->rootGroup()->findGroupByUuid(group3Uuid);
    QVERIFY(group3DestinationMerged2 != nullptr);
    QCOMPARE(group3DestinationMerged2->parent(), dbDestination->rootGroup()->findChildByName("group2"));
    QCOMPARE(group3DestinationMerged1->timeInfo().locationChanged(), movedLocationChanged);
}

/**
 * The first merge should create new entries, the
 * second should only sync them, since they have
 * been created with the same UUIDs.
 */
void TestMerge::testMergeAndSync()
{
    QScopedPointer<Database> dbDestination(new Database());
    QScopedPointer<Database> dbSource(createTestDatabase());

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 0);

    m_clock->advanceSecond(1);

    Merger merger1(dbSource.data(), dbDestination.data());
    merger1.merge();

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);

    m_clock->advanceSecond(1);

    Merger merger2(dbSource.data(), dbDestination.data());
    merger2.merge();

    // Still only 2 entries, since now we detect which are already present.
    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);
}

/**
 * Custom icons should be brought over when merging.
 */
void TestMerge::testMergeCustomIcons()
{
    QScopedPointer<Database> dbDestination(new Database());
    QScopedPointer<Database> dbSource(createTestDatabase());

    m_clock->advanceSecond(1);

    QUuid customIconId = QUuid::createUuid();

    dbSource->metadata()->addCustomIcon(customIconId, QString("custom icon").toLocal8Bit());
    // Sanity check.
    QVERIFY(dbSource->metadata()->hasCustomIcon(customIconId));

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QVERIFY(dbDestination->metadata()->hasCustomIcon(customIconId));
}

/**
 * No duplicate icons should be created
 */
void TestMerge::testMergeDuplicateCustomIcons()
{
    QScopedPointer<Database> dbDestination(new Database());
    QScopedPointer<Database> dbSource(createTestDatabase());

    m_clock->advanceSecond(1);

    QUuid customIconId = QUuid::createUuid();

    QByteArray customIcon1("custom icon 1");
    QByteArray customIcon2("custom icon 2");

    dbSource->metadata()->addCustomIcon(customIconId, customIcon1);
    dbDestination->metadata()->addCustomIcon(customIconId, customIcon2);
    // Sanity check.
    QVERIFY(dbSource->metadata()->hasCustomIcon(customIconId));
    QVERIFY(dbDestination->metadata()->hasCustomIcon(customIconId));

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QVERIFY(dbDestination->metadata()->hasCustomIcon(customIconId));
    QCOMPARE(dbDestination->metadata()->customIconsOrder().count(), 1);
    QCOMPARE(dbDestination->metadata()->customIcon(customIconId).data, customIcon2);
}

void TestMerge::testMetadata()
{
    QSKIP("Sophisticated merging for Metadata not implemented");
    // TODO HNH: I think a merge of recycle bins would be nice since duplicating them
    //           is not really a good solution - the one to use as final recycle bin
    //           is determined by the merge method - if only one has a bin, this one
    //           will be used - exception is the target has no recycle bin activated
}

void TestMerge::testCustomData()
{
    QScopedPointer<Database> dbDestination(new Database());
    QScopedPointer<Database> dbSource(createTestDatabase());
    QScopedPointer<Database> dbDestination2(new Database());
    QScopedPointer<Database> dbSource2(createTestDatabase());

    m_clock->advanceSecond(1);

    dbDestination->metadata()->customData()->set("toBeDeleted", "value");
    dbDestination->metadata()->customData()->set("key3", "oldValue");

    dbSource2->metadata()->customData()->set("key1", "value1");
    dbSource2->metadata()->customData()->set("key2", "value2");
    dbSource2->metadata()->customData()->set("key3", "newValue");
    dbSource2->metadata()->customData()->set("Browser", "n'8=3W@L^6d->d.]St_>]");

    m_clock->advanceSecond(1);

    dbSource->metadata()->customData()->set("key1", "value1");
    dbSource->metadata()->customData()->set("key2", "value2");
    dbSource->metadata()->customData()->set("key3", "newValue");
    dbSource->metadata()->customData()->set("Browser", "n'8=3W@L^6d->d.]St_>]");

    dbDestination2->metadata()->customData()->set("notToBeDeleted", "value");
    dbDestination2->metadata()->customData()->set("key3", "oldValue");

    // Sanity check.
    QVERIFY(!dbSource->metadata()->customData()->isEmpty());
    QVERIFY(!dbSource2->metadata()->customData()->isEmpty());

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    auto changes = merger.merge();

    QVERIFY(!changes.isEmpty());

    // Source is newer, data should be merged
    QVERIFY(!dbDestination->metadata()->customData()->isEmpty());
    QVERIFY(dbDestination->metadata()->customData()->contains("key1"));
    QVERIFY(dbDestination->metadata()->customData()->contains("key2"));
    QVERIFY(dbDestination->metadata()->customData()->contains("Browser"));
    QVERIFY(!dbDestination->metadata()->customData()->contains("toBeDeleted"));
    QCOMPARE(dbDestination->metadata()->customData()->value("key1"), QString("value1"));
    QCOMPARE(dbDestination->metadata()->customData()->value("key2"), QString("value2"));
    QCOMPARE(dbDestination->metadata()->customData()->value("Browser"), QString("n'8=3W@L^6d->d.]St_>]"));
    QCOMPARE(dbDestination->metadata()->customData()->value("key3"),
             QString("newValue")); // Old value should be replaced

    // Merging again should not do anything if the values are the same.
    m_clock->advanceSecond(1);
    dbSource->metadata()->customData()->set("key3", "oldValue");
    dbSource->metadata()->customData()->set("key3", "newValue");
    Merger merger2(dbSource.data(), dbDestination.data());
    auto changes2 = merger2.merge();
    QVERIFY(changes2.isEmpty());

    Merger merger3(dbSource2.data(), dbDestination2.data());
    merger3.merge();

    // Target is newer, no data is merged
    QVERIFY(!dbDestination2->metadata()->customData()->isEmpty());
    QVERIFY(!dbDestination2->metadata()->customData()->contains("key1"));
    QVERIFY(!dbDestination2->metadata()->customData()->contains("key2"));
    QVERIFY(!dbDestination2->metadata()->customData()->contains("Browser"));
    QVERIFY(dbDestination2->metadata()->customData()->contains("notToBeDeleted"));
    QCOMPARE(dbDestination2->metadata()->customData()->value("key3"),
             QString("oldValue")); // Old value should not be replaced
}

void TestMerge::testDeletedEntry()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    m_clock->advanceSecond(1);

    QPointer<Entry> entry1SourceInitial = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entry1SourceInitial != nullptr);
    QUuid entry1Uuid = entry1SourceInitial->uuid();
    delete entry1SourceInitial;
    QVERIFY(dbSource->containsDeletedObject(entry1Uuid));

    m_clock->advanceSecond(1);

    QPointer<Entry> entry2DestinationInitial = dbDestination->rootGroup()->findEntryByPath("entry2");
    QVERIFY(entry2DestinationInitial != nullptr);
    QUuid entry2Uuid = entry2DestinationInitial->uuid();
    delete entry2DestinationInitial;
    QVERIFY(dbDestination->containsDeletedObject(entry2Uuid));

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QPointer<Entry> entry1DestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entry1DestinationMerged);
    QVERIFY(!dbDestination->containsDeletedObject(entry1Uuid));
    QPointer<Entry> entry2DestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry2");
    QVERIFY(entry2DestinationMerged);
    // Uuid in db and deletedObjects is intended according to KeePass #1752
    QVERIFY(dbDestination->containsDeletedObject(entry2Uuid));

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 2);
}

void TestMerge::testDeletedGroup()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    m_clock->advanceSecond(1);

    QPointer<Group> group2DestinationInitial = dbDestination->rootGroup()->findChildByName("group2");
    QVERIFY(group2DestinationInitial != nullptr);
    auto entry3DestinationCreated = new Entry();
    entry3DestinationCreated->beginUpdate();
    entry3DestinationCreated->setUuid(QUuid::createUuid());
    entry3DestinationCreated->setGroup(group2DestinationInitial);
    entry3DestinationCreated->setTitle("entry3");
    entry3DestinationCreated->endUpdate();

    m_clock->advanceSecond(1);

    QPointer<Group> group1SourceInitial = dbSource->rootGroup()->findChildByName("group1");
    QVERIFY(group1SourceInitial != nullptr);
    QPointer<Entry> entry1SourceInitial = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entry1SourceInitial != nullptr);
    QPointer<Entry> entry2SourceInitial = dbSource->rootGroup()->findEntryByPath("entry2");
    QVERIFY(entry2SourceInitial != nullptr);
    QUuid group1Uuid = group1SourceInitial->uuid();
    QUuid entry1Uuid = entry1SourceInitial->uuid();
    QUuid entry2Uuid = entry2SourceInitial->uuid();
    delete group1SourceInitial;
    QVERIFY(dbSource->containsDeletedObject(group1Uuid));
    QVERIFY(dbSource->containsDeletedObject(entry1Uuid));
    QVERIFY(dbSource->containsDeletedObject(entry2Uuid));

    m_clock->advanceSecond(1);

    QPointer<Group> group2SourceInitial = dbSource->rootGroup()->findChildByName("group2");
    QVERIFY(group2SourceInitial != nullptr);
    QUuid group2Uuid = group2SourceInitial->uuid();
    delete group2SourceInitial;
    QVERIFY(dbSource->containsDeletedObject(group2Uuid));

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    QVERIFY(!dbDestination->containsDeletedObject(group1Uuid));
    QVERIFY(!dbDestination->containsDeletedObject(entry1Uuid));
    QVERIFY(!dbDestination->containsDeletedObject(entry2Uuid));
    QVERIFY(!dbDestination->containsDeletedObject(group2Uuid));

    QPointer<Entry> entry1DestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entry1DestinationMerged);
    QPointer<Entry> entry2DestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry2");
    QVERIFY(entry2DestinationMerged);
    QPointer<Entry> entry3DestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry3");
    QVERIFY(entry3DestinationMerged);
    QPointer<Group> group1DestinationMerged = dbDestination->rootGroup()->findChildByName("group1");
    QVERIFY(group1DestinationMerged);
    QPointer<Group> group2DestinationMerged = dbDestination->rootGroup()->findChildByName("group2");
    QVERIFY(group2DestinationMerged);

    QCOMPARE(dbDestination->rootGroup()->entriesRecursive().size(), 3);
}

void TestMerge::testDeletedRevertedEntry()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    m_clock->advanceSecond(1);

    QPointer<Entry> entry1DestinationInitial = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entry1DestinationInitial != nullptr);
    QUuid entry1Uuid = entry1DestinationInitial->uuid();
    delete entry1DestinationInitial;
    QVERIFY(dbDestination->containsDeletedObject(entry1Uuid));

    m_clock->advanceSecond(1);

    QPointer<Entry> entry2SourceInitial = dbSource->rootGroup()->findEntryByPath("entry2");
    QVERIFY(entry2SourceInitial != nullptr);
    QUuid entry2Uuid = entry2SourceInitial->uuid();
    delete entry2SourceInitial;
    QVERIFY(dbSource->containsDeletedObject(entry2Uuid));

    m_clock->advanceSecond(1);

    QPointer<Entry> entry1SourceInitial = dbSource->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entry1SourceInitial != nullptr);
    entry1SourceInitial->setNotes("Updated");

    QPointer<Entry> entry2DestinationInitial = dbDestination->rootGroup()->findEntryByPath("entry2");
    QVERIFY(entry2DestinationInitial != nullptr);
    entry2DestinationInitial->setNotes("Updated");

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    // Uuid in db and deletedObjects is intended according to KeePass #1752
    QVERIFY(dbDestination->containsDeletedObject(entry1Uuid));
    QVERIFY(!dbDestination->containsDeletedObject(entry2Uuid));

    QPointer<Entry> entry1DestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry1");
    QVERIFY(entry1DestinationMerged);
    QVERIFY(entry1DestinationMerged->notes() == "Updated");
    QPointer<Entry> entry2DestinationMerged = dbDestination->rootGroup()->findEntryByPath("entry2");
    QVERIFY(entry2DestinationMerged);
    QVERIFY(entry2DestinationMerged->notes() == "Updated");
}

void TestMerge::testDeletedRevertedGroup()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    m_clock->advanceSecond(1);

    QPointer<Group> group2SourceInitial = dbSource->rootGroup()->findChildByName("group2");
    QVERIFY(group2SourceInitial);
    QUuid group2Uuid = group2SourceInitial->uuid();
    delete group2SourceInitial;
    QVERIFY(dbSource->containsDeletedObject(group2Uuid));

    m_clock->advanceSecond(1);

    QPointer<Group> group1DestinationInitial = dbDestination->rootGroup()->findChildByName("group1");
    QVERIFY(group1DestinationInitial);
    QUuid group1Uuid = group1DestinationInitial->uuid();
    delete group1DestinationInitial;
    QVERIFY(dbDestination->containsDeletedObject(group1Uuid));

    m_clock->advanceSecond(1);

    QPointer<Group> group1SourceInitial = dbSource->rootGroup()->findChildByName("group1");
    QVERIFY(group1SourceInitial);
    group1SourceInitial->setNotes("Updated");

    m_clock->advanceSecond(1);

    QPointer<Group> group2DestinationInitial = dbDestination->rootGroup()->findChildByName("group2");
    QVERIFY(group2DestinationInitial);
    group2DestinationInitial->setNotes("Updated");

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    // Uuid in db and deletedObjects is intended according to KeePass #1752
    QVERIFY(dbDestination->containsDeletedObject(group1Uuid));
    QVERIFY(!dbDestination->containsDeletedObject(group2Uuid));

    QPointer<Group> group1DestinationMerged = dbDestination->rootGroup()->findChildByName("group1");
    QVERIFY(group1DestinationMerged);
    QVERIFY(group1DestinationMerged->notes() == "Updated");
    QPointer<Group> group2DestinationMerged = dbDestination->rootGroup()->findChildByName("group2");
    QVERIFY(group2DestinationMerged);
    QVERIFY(group2DestinationMerged->notes() == "Updated");
}

/**
 * If the group is updated in the source database, and the
 * destination database after, the group should remain the
 * same.
 */
void TestMerge::testResolveGroupConflictOlder()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    // sanity check
    QPointer<Group> groupSourceInitial = dbSource->rootGroup()->findChildByName("group1");
    QVERIFY(groupSourceInitial != nullptr);

    // Make sure the two changes have a different timestamp.
    m_clock->advanceSecond(1);

    groupSourceInitial->setName("group1 updated in source");

    // Make sure the two changes have a different timestamp.
    m_clock->advanceSecond(1);

    QPointer<Group> groupDestinationUpdated = dbDestination->rootGroup()->findChildByName("group1");
    groupDestinationUpdated->setName("group1 updated in destination");

    m_clock->advanceSecond(1);

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();

    // sanity check
    QPointer<Group> groupDestinationMerged =
        dbDestination->rootGroup()->findChildByName("group1 updated in destination");
    QVERIFY(groupDestinationMerged != nullptr);
}

void TestMerge::testMergeNotModified()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    QSignalSpy modifiedSignalSpy(dbDestination.data(), SIGNAL(modified()));
    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();
    QTRY_VERIFY(modifiedSignalSpy.empty());
}

void TestMerge::testMergeModified()
{
    QScopedPointer<Database> dbDestination(createTestDatabase());
    QScopedPointer<Database> dbSource(
        createTestDatabaseStructureClone(dbDestination.data(), Entry::CloneNoFlags, Group::CloneIncludeEntries));

    QSignalSpy modifiedSignalSpy(dbDestination.data(), SIGNAL(modified()));
    // Make sure the two changes have a different timestamp.
    QTest::qSleep(1);
    Entry* entry = dbSource->rootGroup()->findEntryByPath("entry1");
    entry->beginUpdate();
    entry->setTitle("new title");
    entry->endUpdate();

    Merger merger(dbSource.data(), dbDestination.data());
    merger.merge();
    QTRY_VERIFY(!modifiedSignalSpy.empty());
}

Database* TestMerge::createTestDatabase()
{
    auto db = new Database();

    auto group1 = new Group();
    group1->setName("group1");
    group1->setUuid(QUuid::createUuid());

    auto group2 = new Group();
    group2->setName("group2");
    group2->setUuid(QUuid::createUuid());

    auto entry1 = new Entry();
    entry1->setUuid(QUuid::createUuid());
    auto entry2 = new Entry();
    entry2->setUuid(QUuid::createUuid());

    m_clock->advanceYear(1);

    // Give Entry 1 a history
    entry1->beginUpdate();
    entry1->setGroup(group1);
    entry1->setTitle("entry1");
    entry1->endUpdate();

    // Give Entry 2 a history
    entry2->beginUpdate();
    entry2->setGroup(group1);
    entry2->setTitle("entry2");
    entry2->endUpdate();

    group1->setParent(db->rootGroup());
    group2->setParent(db->rootGroup());

    return db;
}

Database* TestMerge::createTestDatabaseStructureClone(Database* source, int entryFlags, int groupFlags)
{
    auto db = new Database();
    auto oldGroup = db->setRootGroup(source->rootGroup()->clone(static_cast<Entry::CloneFlag>(entryFlags),
                                                                static_cast<Group::CloneFlag>(groupFlags)));
    delete oldGroup;
    return db;
}
