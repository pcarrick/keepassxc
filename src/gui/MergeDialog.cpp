/*
 *  Copyright (C) 2025 KeePassXC Team <team@keepassxc.org>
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

#include "MergeDialog.h"
#include "ui_MergeDialog.h"

#include "core/Clock.h"
#include "core/Config.h"
#include "core/CustomData.h"
#include "core/Database.h"
#include "core/Entry.h"
#include "core/Group.h"
#include "core/Metadata.h"
#include "gui/styles/StateColorPalette.h"

#include <QPushButton>
#include <QScopedValueRollback>
#include <QScreen>
#include <QSet>
#include <QShortcut>

#include <algorithm>
#include <functional>
#include <tuple>

namespace
{
    // Role holding the date a date cell is sorted by
    constexpr int SortDateRole = Qt::UserRole;
    // Role holding the row's index into the change list, which stays valid after sorting
    constexpr int ChangeIndexRole = Qt::UserRole + 1;
    // A cell whose text is a warning: it stays red when its row is greyed out
    constexpr int WarningRole = Qt::UserRole + 2;

    // A name without the " - Clone" suffixes that cloning adds, to match a clone with its original
    QString withoutCloneSuffix(QString name)
    {
        const QString suffix(" - Clone");
        while (name.endsWith(suffix)) {
            name.chop(suffix.size());
        }
        return name;
    }

    // The row reporting a change to the database's list of deleted items
    bool isDeletedObjectsRow(const Merger::Change& change)
    {
        return change.type() == Merger::Change::Type::Metadata && change.details() == Merger::deletedObjectsDetails();
    }

    // Sorts date cells by their date instead of their text, with empty dates always at the bottom
    class ChangeTableItem : public QTableWidgetItem
    {
    public:
        using QTableWidgetItem::QTableWidgetItem;

        bool operator<(const QTableWidgetItem& other) const override
        {
            // The checkbox column sorts by its tick
            const auto check = data(Qt::CheckStateRole);
            const auto otherCheck = other.data(Qt::CheckStateRole);
            if (check.isValid() && otherCheck.isValid()) {
                return check.toInt() < otherCheck.toInt();
            }
            const auto date = data(SortDateRole);
            const auto otherDate = other.data(SortDateRole);
            if (!date.canConvert<QDateTime>() || !otherDate.canConvert<QDateTime>()) {
                return QTableWidgetItem::operator<(other);
            }

            const auto dateTime = date.toDateTime();
            const auto otherDateTime = otherDate.toDateTime();
            if (dateTime.isValid() != otherDateTime.isValid()) {
                // Qt reverses this comparison for a descending sort, so take the order into account
                // to keep the empty dates at the bottom in both directions
                const bool ascending =
                    !tableWidget() || tableWidget()->horizontalHeader()->sortIndicatorOrder() == Qt::AscendingOrder;
                return dateTime.isValid() == ascending;
            }
            return dateTime < otherDateTime;
        }
    };
    // One line of the comparison pane: a field and its value in each version
    struct CompareRow
    {
        enum class Kind
        {
            Text,
            Password,
            Notes
        };

        QString field;
        Kind kind = Kind::Text;
        QString yours;
        QString incoming;
        bool hasYours = false;
        bool hasIncoming = false;
        bool differs = false;
        // Shown even when only differing fields are listed
        bool alwaysShown = false;
        // Time rows: the newer side is shown in bold
        bool yoursNewer = false;
        bool incomingNewer = false;
        // The field the merge compared to decide this change
        bool decides = false;
    };

    template <typename T>
    CompareRow& addCompareRow(QList<CompareRow>& rows,
                              const QString& field,
                              const T* yours,
                              const T* incoming,
                              const std::function<QString(const T*)>& value,
                              const std::function<bool(const T*, const T*)>& equal = {},
                              CompareRow::Kind kind = CompareRow::Kind::Text)
    {
        CompareRow row;
        row.field = field;
        row.kind = kind;
        if (yours) {
            row.yours = value(yours);
            row.hasYours = true;
        }
        if (incoming) {
            row.incoming = value(incoming);
            row.hasIncoming = true;
        }
        if (yours && incoming) {
            row.differs = equal ? !equal(yours, incoming) : row.yours != row.incoming;
        }
        rows << row;
        return rows.last();
    }

    // A time row, with the newer side in bold
    template <typename T>
    CompareRow& addTimeRow(QList<CompareRow>& rows,
                           const QString& field,
                           const T* yours,
                           const T* incoming,
                           const std::function<QDateTime(const T*)>& time)
    {
        auto& row = addCompareRow<T>(
            rows, field, yours, incoming, [&time](const T* item) { return Clock::toString(time(item).toLocalTime()); });
        if (yours && incoming) {
            const auto yoursTime = time(yours).toSecsSinceEpoch();
            const auto incomingTime = time(incoming).toSecsSinceEpoch();
            row.differs = yoursTime != incomingTime;
            row.yoursNewer = yoursTime > incomingTime;
            row.incomingNewer = incomingTime > yoursTime;
        }
        return row;
    }

    template <typename T> void addModifiedRow(QList<CompareRow>& rows, const T* yours, const T* incoming)
    {
        addTimeRow<T>(rows, MergeDialog::tr("Modified"), yours, incoming, [](const T* item) {
            return item->timeInfo().lastModificationTime();
        }).alwaysShown = true;
    }

    // When the item was last moved; a move is decided by this time, not by the modification time
    template <typename T> void addLocationChangedRow(QList<CompareRow>& rows, const T* yours, const T* incoming)
    {
        addTimeRow<T>(rows, MergeDialog::tr("Location changed"), yours, incoming, [](const T* item) {
            return item->timeInfo().locationChanged();
        });
    }

    // Older versions the incoming entry has that yours doesn't, matched by modification time
    int newHistoryVersions(const Entry* yours, const Entry* incoming)
    {
        if (!yours || !incoming) {
            return 0;
        }
        QSet<qint64> known{yours->timeInfo().lastModificationTime().toSecsSinceEpoch()};
        for (const auto* item : yours->historyItems()) {
            known.insert(item->timeInfo().lastModificationTime().toSecsSinceEpoch());
        }
        const auto items = incoming->historyItems();
        return static_cast<int>(std::count_if(items.cbegin(), items.cend(), [&known](const Entry* item) {
            return !known.contains(item->timeInfo().lastModificationTime().toSecsSinceEpoch());
        }));
    }

    // "incoming 21/11/2026 is newer than yours 01/11/2026" and the like, for the decision line
    QString compareTimes(const QDateTime& yours, const QDateTime& incoming)
    {
        const auto yoursText = Clock::toString(yours.toLocalTime());
        const auto incomingText = Clock::toString(incoming.toLocalTime());
        const auto yoursSecs = yours.toSecsSinceEpoch();
        const auto incomingSecs = incoming.toSecsSinceEpoch();
        if (incomingSecs > yoursSecs) {
            return MergeDialog::tr("incoming %1 is newer than yours %2").arg(incomingText, yoursText);
        }
        if (yoursSecs > incomingSecs) {
            return MergeDialog::tr("yours %1 is newer than incoming %2").arg(yoursText, incomingText);
        }
        return MergeDialog::tr("same time on both sides (%1), yours is kept").arg(yoursText);
    }

    template <typename T> QString expiryText(const T* item)
    {
        return item->timeInfo().expires() ? Clock::toString(item->timeInfo().expiryTime().toLocalTime())
                                          : MergeDialog::tr("Never");
    }

    // The entry's plugin data names, without the internal last-modified marker
    QStringList pluginDataKeys(const Entry* entry)
    {
        auto keys = entry->customData()->keys();
        keys.removeAll(CustomData::LastModified);
        keys.sort();
        return keys;
    }

    QList<CompareRow> compareEntries(const Entry* yours, const Entry* incoming)
    {
        using Kind = CompareRow::Kind;
        QList<CompareRow> rows;
        addModifiedRow<Entry>(rows, yours, incoming);
        addCompareRow<Entry>(rows, MergeDialog::tr("Group"), yours, incoming, [](const Entry* entry) {
            return entry->group() ? entry->group()->fullPath() : QString();
        });
        addLocationChangedRow<Entry>(rows, yours, incoming);
        addCompareRow<Entry>(
            rows, MergeDialog::tr("Title"), yours, incoming, [](const Entry* entry) { return entry->title(); });
        addCompareRow<Entry>(
            rows, MergeDialog::tr("Username"), yours, incoming, [](const Entry* entry) { return entry->username(); });
        addCompareRow<Entry>(
            rows,
            MergeDialog::tr("Password"),
            yours,
            incoming,
            [](const Entry* entry) { return entry->password(); },
            {},
            Kind::Password);
        addCompareRow<Entry>(
            rows, MergeDialog::tr("URL"), yours, incoming, [](const Entry* entry) { return entry->url(); });
        addCompareRow<Entry>(
            rows,
            MergeDialog::tr("Notes"),
            yours,
            incoming,
            [](const Entry* entry) { return entry->notes(); },
            {},
            Kind::Notes);
        addCompareRow<Entry>(rows, MergeDialog::tr("Tags"), yours, incoming, [](const Entry* entry) {
            return entry->tagList().join(", ");
        });
        addCompareRow<Entry>(
            rows, MergeDialog::tr("Expires"), yours, incoming, [](const Entry* entry) { return expiryText(entry); });
        // Only whether TOTP is set is shown, never its secret
        addCompareRow<Entry>(
            rows,
            MergeDialog::tr("TOTP"),
            yours,
            incoming,
            [](const Entry* entry) { return entry->hasTotp() ? MergeDialog::tr("Set") : MergeDialog::tr("Not set"); },
            [](const Entry* a, const Entry* b) { return a->totpSettingsString() == b->totpSettingsString(); });
        addCompareRow<Entry>(
            rows,
            MergeDialog::tr("Attachments"),
            yours,
            incoming,
            [](const Entry* entry) { return entry->attachments()->keys().join(", "); },
            [](const Entry* a, const Entry* b) { return *a->attachments() == *b->attachments(); });
        // Attribute names only: their values may be protected
        addCompareRow<Entry>(
            rows,
            MergeDialog::tr("Attributes"),
            yours,
            incoming,
            [](const Entry* entry) { return entry->attributes()->customKeys().join(", "); },
            [](const Entry* a, const Entry* b) {
                const auto keys = a->attributes()->customKeys();
                if (keys != b->attributes()->customKeys()) {
                    return false;
                }
                return std::all_of(keys.cbegin(), keys.cend(), [a, b](const QString& key) {
                    return a->attributes()->value(key) == b->attributes()->value(key);
                });
            });
        // Plugin data (e.g. the browser extension's site permissions): names only, as in the entry editor
        addCompareRow<Entry>(
            rows,
            MergeDialog::tr("Plugin Data"),
            yours,
            incoming,
            [](const Entry* entry) { return pluginDataKeys(entry).join(", "); },
            [](const Entry* a, const Entry* b) {
                const auto keys = pluginDataKeys(a);
                if (keys != pluginDataKeys(b)) {
                    return false;
                }
                return std::all_of(keys.cbegin(), keys.cend(), [a, b](const QString& key) {
                    return a->customData()->value(key) == b->customData()->value(key);
                });
            });
        addCompareRow<Entry>(rows, MergeDialog::tr("History"), yours, incoming, [](const Entry* entry) {
            return MergeDialog::tr("%n version(s)", "", entry->historyItems().size());
        });
        return rows;
    }

    QList<CompareRow> compareGroups(const Group* yours, const Group* incoming)
    {
        QList<CompareRow> rows;
        addModifiedRow<Group>(rows, yours, incoming);
        addCompareRow<Group>(
            rows, MergeDialog::tr("Name"), yours, incoming, [](const Group* group) { return group->name(); });
        addCompareRow<Group>(
            rows, MergeDialog::tr("Path"), yours, incoming, [](const Group* group) { return group->fullPath(); });
        addLocationChangedRow<Group>(rows, yours, incoming);
        addCompareRow<Group>(
            rows,
            MergeDialog::tr("Notes"),
            yours,
            incoming,
            [](const Group* group) { return group->notes(); },
            {},
            CompareRow::Kind::Notes);
        addCompareRow<Group>(
            rows, MergeDialog::tr("Expires"), yours, incoming, [](const Group* group) { return expiryText(group); });
        return rows;
    }

    const QString HiddenValue = QString("●").repeated(6);
} // namespace

MergeDialog::MergeDialog(QSharedPointer<Database> source, QSharedPointer<Database> target, QWidget* parent)
    : QDialog(parent)
    , m_ui(new Ui::MergeDialog())
    , m_headerContextMenu(new QMenu())
    , m_sourceDatabase(std::move(source))
    , m_targetDatabase(std::move(target))
{
    setAttribute(Qt::WA_DeleteOnClose);
    // block input to other windows since other interactions can lead to unexpected merge results
    setWindowModality(Qt::WindowModality::ApplicationModal);
    // Maximize helps with wide tables and long notes; no minimize, since the dialog blocks the main window
    setWindowFlag(Qt::WindowMaximizeButtonHint);

    m_ui->setupUi(this);

    m_ui->buttonBox->button(QDialogButtonBox::Ok)->setText(tr("Merge"));
    m_ui->buttonBox->button(QDialogButtonBox::Ok)->setFocus();

    connect(m_ui->buttonBox, &QDialogButtonBox::rejected, this, &MergeDialog::cancelMerge);
    connect(m_ui->buttonBox, &QDialogButtonBox::accepted, this, &MergeDialog::performMerge);

    setupChangeTable();
    updateChangeTable();
    connect(m_ui->changeTable, &QTableWidget::itemChanged, this, &MergeDialog::onChangeItemChanged);
    setupComparePane();

    // Open at the size used last time, but never larger than the screen
    auto size = config()->get(Config::GUI_MergeDialogSize).toSize();
    if (const auto* screen = parent ? parent->screen() : QGuiApplication::primaryScreen()) {
        size = size.boundedTo(screen->availableGeometry().size());
    }
    if (size.isValid()) {
        resize(size);
    }

    // History-only rows can be hidden; sorting moves rows, so hide them again afterwards
    connect(m_ui->hideHistoryOnlyCheckBox, &QCheckBox::toggled, this, &MergeDialog::applyHistoryOnlyFilter);
    connect(m_ui->changeTable->model(), &QAbstractItemModel::layoutChanged, this, &MergeDialog::applyHistoryOnlyFilter);
    applyHistoryOnlyFilter();
}

MergeDialog::MergeDialog(const Merger::ChangeList& changes, QWidget* parent)
    : QDialog(parent)
    , m_ui(new Ui::MergeDialog())
    , m_headerContextMenu(new QMenu())
    , m_changes(changes)
{
    setAttribute(Qt::WA_DeleteOnClose);

    m_ui->setupUi(this);

    m_ui->buttonBox->button(QDialogButtonBox::Ok)->setFocus();
    m_ui->buttonBox->button(QDialogButtonBox::Abort)->hide();

    connect(m_ui->buttonBox, &QDialogButtonBox::accepted, this, &MergeDialog::close);

    setupChangeTable();
    // Without the databases there is nothing to compare
    m_ui->comparePane->hide();
    m_ui->hideHistoryOnlyCheckBox->hide();
    m_ui->historyLimitLabel->hide();
}

MergeDialog::~MergeDialog() = default;

QVector<MergeDialog::MergeDialogColumns> MergeDialog::columns()
{
    return {MergeDialogColumns::Selected,
            MergeDialogColumns::Group,
            MergeDialogColumns::Title,
            MergeDialogColumns::Uuid,
            MergeDialogColumns::Type,
            MergeDialogColumns::Outcome,
            MergeDialogColumns::TargetTime,
            MergeDialogColumns::SourceTime,
            MergeDialogColumns::Details};
}

int MergeDialog::columnIndex(MergeDialogColumns column)
{
    return columns().indexOf(column);
}

QString MergeDialog::columnName(MergeDialogColumns column)
{
    switch (column) {
    case MergeDialogColumns::Selected:
        return QString("✓");
    case MergeDialogColumns::Group:
        return tr("Group");
    case MergeDialogColumns::Title:
        return tr("Title");
    case MergeDialogColumns::Uuid:
        return tr("UUID");
    case MergeDialogColumns::Type:
        return tr("Change");
    case MergeDialogColumns::Outcome:
        return tr("Outcome");
    case MergeDialogColumns::TargetTime:
        return tr("Yours modified");
    case MergeDialogColumns::SourceTime:
        return tr("Incoming modified");
    case MergeDialogColumns::Details:
        return tr("Details");
    }
    return {};
}

// Red, from the theme's error color, so it stays readable in light and dark themes
QColor MergeDialog::warningColor()
{
    return StateColorPalette().color(StateColorPalette::ColorRole::Error);
}

QString MergeDialog::outcomeText(const Merger::Change& change) const
{
    using Outcome = Merger::Change::Outcome;
    // The table shows names as they are in your database now; say when the incoming one replaces it
    QString newName;
    if (m_sourceDatabase && m_targetDatabase && change.type() == Merger::Change::Type::Modified) {
        if (change.isGroup()) {
            const auto* yours = m_targetDatabase->rootGroup()->findGroupByUuid(change.uuid());
            const auto* incoming = m_sourceDatabase->rootGroup()->findGroupByUuid(change.uuid());
            if (yours && incoming && yours->name() != incoming->name()) {
                newName = incoming->name();
            }
        } else if (change.outcome() == Outcome::IncomingReplacesCurrent) {
            const auto* yours = m_targetDatabase->rootGroup()->findEntryByUuid(change.uuid());
            const auto* incoming = m_sourceDatabase->rootGroup()->findEntryByUuid(change.uuid());
            if (yours && incoming && yours->title() != incoming->title()) {
                newName = incoming->title();
            }
        }
    }

    switch (change.outcome()) {
    case Outcome::IncomingReplacesCurrent:
        if (!newName.isEmpty()) {
            return tr("Renamed, incoming is newer, yours goes to history");
        }
        return tr("Incoming is newer, history added");
    case Outcome::IncomingAddedToHistory:
        return tr("Yours is newer, history added");
    case Outcome::IncomingHistoryOnly:
        return tr("No changes, history added");
    case Outcome::SameTimestampConflict:
        return tr("Conflict (same time), yours kept: check manually");
    case Outcome::TargetNewerThanDeletion:
        return tr("Deleted on incoming, modified, deleted if ticked");
    case Outcome::DeletedInTarget:
        // The yours time of this row is your deletion time
        return change.sourceTime() > change.targetTime() ? tr("Deleted, modified, comes back if ticked")
                                                         : tr("Deleted, comes back if ticked");
    case Outcome::None:
        break;
    }

    switch (change.type()) {
    case Merger::Change::Type::Added:
        if (m_twinGroups.contains(change.uuid())) {
            return tr("Added, same name, duplicate possible");
        }
        if (m_duplicateEntries.contains(change.uuid())) {
            return tr("Added, possible duplicate");
        }
        return tr("Added, new entry");
    case Merger::Change::Type::Moved:
        return tr("Moved, incoming move is newer");
    case Merger::Change::Type::Modified:
        // Groups have no history: the incoming settings replace yours
        if (!change.isGroup()) {
            return change.outcomeString();
        }
        return newName.isEmpty() ? tr("Incoming is newer") : tr("Renamed, incoming is newer");
    case Merger::Change::Type::Deleted:
        return tr("Deleted on incoming: deleted if ticked");
    default:
        break;
    }
    return change.outcomeString();
}

QString MergeDialog::cellValue(const Merger::Change& change, MergeDialogColumns column) const
{
    switch (column) {
    case MergeDialogColumns::Selected:
        break;
    case MergeDialogColumns::Group:
        return change.group();
    case MergeDialogColumns::Title:
        // Groups have no title: say what the row is, since the Group column alone doesn't show it
        if (change.isGroup()) {
            return tr("Group");
        }
        return change.title();
    case MergeDialogColumns::Uuid:
        if (!change.uuid().isNull()) {
            return change.uuid().toString();
        }
        break;
    case MergeDialogColumns::Type:
        return change.typeString();
    case MergeDialogColumns::Outcome:
        return outcomeText(change);
    case MergeDialogColumns::TargetTime:
        if (change.targetTime().isValid()) {
            return Clock::toString(change.targetTime().toLocalTime());
        }
        break;
    case MergeDialogColumns::SourceTime:
        if (change.sourceTime().isValid()) {
            return Clock::toString(change.sourceTime().toLocalTime());
        }
        break;
    case MergeDialogColumns::Details: {
        // Warn in the row when the history limits drop older versions; the full text is in the tooltip
        // and above the comparison pane
        if (change.droppedHistoryString().isEmpty()) {
            return change.details();
        }
        const auto dropped = tr("History Limit");
        return change.details().isEmpty() ? QString("⚠ %1").arg(dropped)
                                          : QString("%1; ⚠ %2").arg(change.details(), dropped);
    }
    }
    return {};
}

bool MergeDialog::isColumnHiddenByDefault(MergeDialogColumns column)
{
    return column == MergeDialogColumns::Uuid;
}

void MergeDialog::setupChangeTable()
{
    Q_ASSERT(m_ui);
    Q_ASSERT(m_ui->changeTable);

    m_ui->changeTable->verticalHeader()->setVisible(false);
    m_ui->changeTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeMode::Interactive);
    m_ui->changeTable->horizontalHeader()->setContextMenuPolicy(Qt::ActionsContextMenu);

    m_ui->changeTable->setShowGrid(false);
    m_ui->changeTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_ui->changeTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_ui->changeTable->setSelectionMode(QAbstractItemView::SingleSelection);

    // Create the header context menu; the checkbox column can't be hidden
    for (auto column : columns()) {
        if (column == MergeDialogColumns::Selected) {
            continue;
        }
        auto* action = new QAction(columnName(column), this);
        action->setCheckable(true);
        action->setChecked(!isColumnHiddenByDefault(column));
        connect(action, &QAction::toggled, [this, column](bool checked) {
            m_ui->changeTable->setColumnHidden(columnIndex(column), !checked);
            m_ui->changeTable->horizontalHeader()->resizeSections(QHeaderView::ResizeMode::ResizeToContents);
        });
        m_ui->changeTable->horizontalHeader()->addAction(action);
    }
}

void MergeDialog::updateChangeTable()
{
    Q_ASSERT(m_ui);
    Q_ASSERT(m_ui->changeTable);
    Q_ASSERT(m_sourceDatabase.get());
    Q_ASSERT(m_targetDatabase.get());

    // Deletions are merged too (Synchronize mode), each as a row that is applied only when ticked
    Merger preview(m_sourceDatabase.data(), m_targetDatabase.get());
    preview.setForcedMergeMode(Group::Synchronize);
    preview.setSelection({});
    m_changes = preview.merge(true);
    setupSelection();
    // Empty the table first: findDuplicates changes ticks, which also updates the rows on show
    m_ui->changeTable->setRowCount(0);
    findDuplicates();

    // Fill the table unsorted, otherwise rows move while they are being added
    m_ui->changeTable->setSortingEnabled(false);
    m_ui->changeTable->clear();

    auto allColumns = columns();
    m_ui->changeTable->setColumnCount(allColumns.size());
    m_ui->changeTable->setRowCount(m_changes.size());
    for (auto column : allColumns) {
        auto name = columnName(column);
        auto index = columnIndex(column);

        m_ui->changeTable->setHorizontalHeaderItem(index, new QTableWidgetItem(name));
        m_ui->changeTable->setColumnHidden(index, isColumnHiddenByDefault(column));
    }
    for (int row = 0; row < m_changes.size(); ++row) {
        const auto& change = m_changes[row];
        for (auto column : allColumns) {
            auto* item = new ChangeTableItem(cellValue(change, column));
            item->setData(ChangeIndexRole, row);
            // Database-wide bookkeeping (e.g. the list of deleted items) follows the other rows: no checkbox
            if (column == MergeDialogColumns::Selected && change.type() != Merger::Change::Type::Metadata) {
                item->setFlags((item->flags() | Qt::ItemIsUserCheckable) & ~Qt::ItemIsEditable);
                item->setCheckState(m_ticked.value(row, true) ? Qt::Checked : Qt::Unchecked);
                item->setToolTip(tr("Ticked: the change is merged. Not ticked: yours stays as it is."));
            }
            if (isDeletedObjectsRow(change)) {
                item->setToolTip(tr("KeePassXC keeps a list of deleted items so a merge can tell deleted from never "
                                    "existed. This merge updates that list."));
            }
            if (column == MergeDialogColumns::TargetTime) {
                item->setData(SortDateRole, change.targetTime());
            } else if (column == MergeDialogColumns::SourceTime) {
                item->setData(SortDateRole, change.sourceTime());
            }
            // Group rows stand out: their path and the "Group" label are bold
            if (change.isGroup() && (column == MergeDialogColumns::Group || column == MergeDialogColumns::Title)) {
                auto font = item->font();
                font.setBold(true);
                item->setFont(font);
            }
            // Warnings are red: the history limit warning in Details, and the outcome of a conflict or a
            // possible duplicate
            if ((column == MergeDialogColumns::Details && !change.droppedHistoryString().isEmpty())
                || (column == MergeDialogColumns::Outcome && isWarningOutcome(change))) {
                item->setForeground(warningColor());
                item->setData(WarningRole, true);
                if (column == MergeDialogColumns::Details) {
                    item->setToolTip(change.droppedHistoryString());
                }
            }
            m_ui->changeTable->setItem(row, columnIndex(column), item);
        }
        showTick(row, m_ticked.value(row, true));
        // Mark the newer of the two modification times in bold
        if (change.targetTime().isValid() && change.sourceTime().isValid()
            && change.targetTime() != change.sourceTime()) {
            const auto newerColumn = change.targetTime() > change.sourceTime() ? MergeDialogColumns::TargetTime
                                                                               : MergeDialogColumns::SourceTime;
            auto* item = m_ui->changeTable->item(row, columnIndex(newerColumn));
            auto font = item->font();
            font.setBold(true);
            item->setFont(font);
        }
    }

    // Summary above the table when the history limits drop older versions
    const auto lossy = std::count_if(m_changes.cbegin(), m_changes.cend(), [](const Merger::Change& change) {
        return change.droppedTargetHistory() > 0 || change.droppedSourceHistory() > 0;
    });
    m_ui->historyLimitLabel->setText(tr("⚠ %n entry(s) will lose older versions because of the history limit. "
                                        "You can raise the limit in Database Settings → General before merging.",
                                        "",
                                        static_cast<int>(lossy)));
    m_ui->historyLimitLabel->setStyleSheet(QString("color: %1;").arg(warningColor().name()));
    m_ui->historyLimitLabel->setVisible(lossy > 0);

    // Start in merge order; clicking a column header sorts by it
    m_ui->changeTable->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    m_ui->changeTable->setSortingEnabled(true);
    m_ui->changeTable->horizontalHeader()->resizeSections(QHeaderView::ResizeMode::ResizeToContents);
}

void MergeDialog::setupComparePane()
{
    Q_ASSERT(m_ui);
    auto* table = m_ui->compareTable;
    table->setColumnCount(4);
    table->setHorizontalHeaderLabels({"", tr("Field"), tr("Yours"), tr("Incoming")});
    table->horizontalHeaderItem(0)->setToolTip(
        tr("▶ marks the field the merge decided by; ≠ marks a field that differs"));
    table->verticalHeader()->setVisible(false);
    table->setShowGrid(false);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->setFocusPolicy(Qt::NoFocus);
    // Notes are shown in full: long text wraps and the row grows to fit it
    table->setWordWrap(true);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);

    m_ui->splitter->setStretchFactor(0, 3);
    m_ui->splitter->setStretchFactor(1, 2);

    connect(m_ui->changeTable, &QTableWidget::itemSelectionChanged, this, &MergeDialog::onChangeSelected);
    connect(m_ui->showAllFieldsCheckBox, &QCheckBox::toggled, this, &MergeDialog::updateComparePane);
    connect(m_ui->showPasswordsCheckBox, &QCheckBox::toggled, this, &MergeDialog::updateComparePane);
    connect(m_ui->showNotesCheckBox, &QCheckBox::toggled, this, &MergeDialog::updateComparePane);

    updateComparePane();
}

void MergeDialog::onChangeSelected()
{
    // Passwords and notes are hidden again for every newly selected row
    for (auto* checkBox : {m_ui->showPasswordsCheckBox, m_ui->showNotesCheckBox}) {
        QSignalBlocker blocker(checkBox);
        checkBox->setChecked(false);
    }
    updateComparePane();
}

void MergeDialog::updateComparePane()
{
    auto* table = m_ui->compareTable;
    table->setRowCount(0);

    const Merger::Change* change = nullptr;
    const auto selected = m_ui->changeTable->selectedItems();
    if (!selected.isEmpty()) {
        bool ok = false;
        const int index = selected.first()->data(ChangeIndexRole).toInt(&ok);
        if (ok && index >= 0 && index < m_changes.size()) {
            change = &m_changes[index];
        }
    }
    if (!change) {
        m_ui->compareTitleLabel->setText(tr("Select a row to compare both versions."));
        return;
    }

    QList<CompareRow> rows;
    // Times of both versions, for the line that says what decided the change
    QDateTime yoursModified, incomingModified, yoursMoved, incomingMoved;
    int newVersions = 0;
    const auto uuid = change->uuid();
    if (!uuid.isNull() && m_sourceDatabase && m_targetDatabase) {
        // A possible duplicate is compared with your item of the same name
        const auto* yoursEntry = m_targetDatabase->rootGroup()->findEntryByUuid(uuid);
        if (!yoursEntry) {
            yoursEntry = m_duplicateEntries.value(uuid);
        }
        const auto* incomingEntry = m_sourceDatabase->rootGroup()->findEntryByUuid(uuid);
        if (yoursEntry || incomingEntry) {
            rows = compareEntries(yoursEntry, incomingEntry);
            if (yoursEntry && incomingEntry) {
                yoursModified = yoursEntry->timeInfo().lastModificationTime();
                incomingModified = incomingEntry->timeInfo().lastModificationTime();
                yoursMoved = yoursEntry->timeInfo().locationChanged();
                incomingMoved = incomingEntry->timeInfo().locationChanged();
                newVersions = newHistoryVersions(yoursEntry, incomingEntry);
            }
        } else {
            const Group* yoursGroup = m_targetDatabase->rootGroup()->findGroupByUuid(uuid);
            if (!yoursGroup) {
                yoursGroup = m_twinGroups.value(uuid);
            }
            const Group* incomingGroup = m_sourceDatabase->rootGroup()->findGroupByUuid(uuid);
            if (yoursGroup || incomingGroup) {
                rows = compareGroups(yoursGroup, incomingGroup);
            }
            if (yoursGroup && incomingGroup) {
                yoursModified = yoursGroup->timeInfo().lastModificationTime();
                incomingModified = incomingGroup->timeInfo().lastModificationTime();
                yoursMoved = yoursGroup->timeInfo().locationChanged();
                incomingMoved = incomingGroup->timeInfo().locationChanged();
            }
        }
    }

    // Say which value the merge compared, and mark that field in the grid
    using DecidedBy = Merger::Change::DecidedBy;
    QString decision;
    QString decidingField;
    switch (change->decidedBy()) {
    case DecidedBy::ModificationTime:
        decidingField = tr("Modified");
        if (yoursModified.isValid() && incomingModified.isValid()) {
            decision = compareTimes(yoursModified, incomingModified);
        }
        break;
    case DecidedBy::LocationChanged:
        decidingField = tr("Location changed");
        if (yoursMoved.isValid() && incomingMoved.isValid()) {
            decision = compareTimes(yoursMoved, incomingMoved);
        }
        break;
    case DecidedBy::History:
        decidingField = tr("History");
        decision = tr("incoming has %n older version(s) you don't have", "", newVersions);
        break;
    case DecidedBy::NotInTarget:
        decision = tr("not in yours");
        break;
    case DecidedBy::DeletionTime:
        decision = tr("deleted on incoming %1, after your last change %2")
                       .arg(Clock::toString(change->sourceTime().toLocalTime()),
                            Clock::toString(change->targetTime().toLocalTime()));
        break;
    // Only the merge's handling of deletions without the window uses ParentDeleted
    case DecidedBy::ParentDeleted:
    case DecidedBy::None:
        break;
    }
    for (auto& row : rows) {
        if (!decidingField.isEmpty() && row.field == decidingField) {
            row.decides = true;
            row.alwaysShown = true;
        }
    }

    // Database-wide rows have no title or group: their details name them
    auto name = change->title().isEmpty() ? change->group() : change->title();
    if (name.isEmpty()) {
        name = change->details();
    }
    const auto summary = outcomeText(*change);
    auto summaryHtml = summary.toHtmlEscaped();
    if (isWarningOutcome(*change)) {
        summaryHtml = QString("<span style=\"color: %1\">%2</span>").arg(warningColor().name(), summaryHtml);
    }
    auto title = summary.isEmpty() ? QString("<b>%1</b>").arg(name.toHtmlEscaped())
                                   : QString("<b>%1</b>: %2").arg(name.toHtmlEscaped(), summaryHtml);
    // The list of deleted items isn't shown anywhere else: say what it is
    if (isDeletedObjectsRow(*change)) {
        title += QString("<br>")
                 + tr("Deleted items list: KeePassXC's record of what was deleted, used by merges. "
                      "Not shown anywhere else; nothing to choose here.")
                       .toHtmlEscaped();
    }
    if (!decision.isEmpty()) {
        const auto decidedBy =
            decidingField.isEmpty()
                ? tr("Decided by: %1").arg(decision.toHtmlEscaped())
                : tr("Decided by %1: %2")
                      .arg(QString("<b>%1</b>").arg(decidingField.toHtmlEscaped()), decision.toHtmlEscaped());
        title += QString("<br>") + decidedBy;
    }
    if (const auto* twin = m_twinGroups.value(uuid)) {
        title += QString("<br>")
                 + tr("Same name as your group %1, which has its own UUID").arg(twin->fullPath()).toHtmlEscaped();
    } else if (const auto* duplicate = m_duplicateEntries.value(uuid)) {
        title += QString("<br>")
                 + tr("Possible duplicate of your entry %1 in %2, which has its own UUID")
                       .arg(duplicate->title(), duplicate->group() ? duplicate->group()->fullPath() : QString())
                       .toHtmlEscaped();
    }
    if (const auto dropped = change->droppedHistoryString(); !dropped.isEmpty()) {
        const auto* metadata = m_targetDatabase ? m_targetDatabase->metadata() : nullptr;
        auto warning = QString("⚠ %1").arg(dropped.toHtmlEscaped());
        if (metadata) {
            const auto maxItems = metadata->historyMaxItems();
            const auto maxSize = metadata->historyMaxSize();
            const auto items = maxItems > -1 ? tr("%n version(s)", "", maxItems) : tr("unlimited versions");
            const auto size =
                maxSize > -1 ? tr("%1 MiB").arg(maxSize / (1024.0 * 1024.0), 0, 'f', 1) : tr("unlimited size");
            warning += QString(" ")
                       + tr("(limit: %1, %2 per entry; Database Settings → General)").arg(items, size).toHtmlEscaped();
        }
        title += QString("<br><span style=\"color: %1\">%2</span>").arg(warningColor().name(), warning);
    }
    m_ui->compareTitleLabel->setText(title);
    if (rows.isEmpty()) {
        return;
    }

    // Added items have nothing to compare against: show their filled fields
    const bool onlyOneSide = !rows.first().hasYours || !rows.first().hasIncoming;
    const bool showAll = m_ui->showAllFieldsCheckBox->isChecked();
    const bool showPasswords = m_ui->showPasswordsCheckBox->isChecked();
    const bool showNotes = m_ui->showNotesCheckBox->isChecked();

    auto display = [&](const CompareRow& row, const QString& value) {
        if (value.isEmpty()) {
            return value;
        }
        if (row.kind == CompareRow::Kind::Password && !showPasswords) {
            return HiddenValue;
        }
        if (row.kind == CompareRow::Kind::Notes && !showNotes) {
            return HiddenValue;
        }
        return value;
    };

    for (const auto& row : rows) {
        bool visible = showAll || row.alwaysShown || row.differs;
        if (onlyOneSide && !showAll) {
            visible = row.alwaysShown || !row.yours.isEmpty() || !row.incoming.isEmpty();
        }
        if (!visible) {
            continue;
        }

        const int index = table->rowCount();
        table->insertRow(index);
        // Top-aligned, so the field name stays next to the start of a long note
        auto addItem = [&](int column, const QString& text) {
            auto* item = new QTableWidgetItem(text);
            item->setTextAlignment(Qt::AlignLeft | Qt::AlignTop);
            table->setItem(index, column, item);
            return item;
        };
        addItem(0, QString(row.decides ? "▶" : "") + QString(row.differs ? "≠" : ""));
        auto* fieldItem = addItem(1, row.field);
        if (row.decides) {
            auto font = fieldItem->font();
            font.setBold(true);
            fieldItem->setFont(font);
        }
        const QList<std::tuple<int, bool, const QString*, bool>> sides = {
            {2, row.hasYours, &row.yours, row.yoursNewer}, {3, row.hasIncoming, &row.incoming, row.incomingNewer}};
        for (const auto& [column, hasValue, value, newer] : sides) {
            auto* item = addItem(column, hasValue ? display(row, *value) : QString());
            if (newer) {
                auto font = item->font();
                font.setBold(true);
                item->setFont(font);
            }
        }
    }
}

void MergeDialog::applyHistoryOnlyFilter()
{
    auto* table = m_ui->changeTable;
    const bool hideHistoryOnly = m_ui->hideHistoryOnlyCheckBox->isChecked();
    int historyOnly = 0;
    for (int row = 0; row < table->rowCount(); ++row) {
        const auto* item = table->item(row, 0);
        bool ok = false;
        const int index = item ? item->data(ChangeIndexRole).toInt(&ok) : -1;
        const bool isHistoryOnly = ok && index >= 0 && index < m_changes.size()
                                   && m_changes[index].outcome() == Merger::Change::Outcome::IncomingHistoryOnly;
        historyOnly += isHistoryOnly ? 1 : 0;
        const bool hide = isHistoryOnly && hideHistoryOnly;
        if (hide && item->isSelected()) {
            table->clearSelection();
        }
        table->setRowHidden(row, hide);
    }
    m_ui->hideHistoryOnlyCheckBox->setText(tr("Hide history-only changes (%1)").arg(historyOnly));
    m_ui->hideHistoryOnlyCheckBox->setEnabled(historyOnly > 0);
}

void MergeDialog::hideEvent(QHideEvent* event)
{
    // Remember the size of the merge confirmation; the change list after a merge keeps its default
    if (m_sourceDatabase) {
        config()->set(Config::GUI_MergeDialogSize, size());
    }
    QDialog::hideEvent(event);
}

bool MergeDialog::isWarningOutcome(const Merger::Change& change) const
{
    return change.outcome() == Merger::Change::Outcome::SameTimestampConflict
           || (change.type() == Merger::Change::Type::Added
               && (m_duplicateEntries.contains(change.uuid()) || m_twinGroups.contains(change.uuid())));
}

void MergeDialog::findDuplicates()
{
    m_twinGroups.clear();
    m_duplicateEntries.clear();
    if (!m_sourceDatabase || !m_targetDatabase) {
        return;
    }
    // Items new to yours: Added rows, but not those deleted in yours (they have the same UUID as before)
    QSet<QUuid> added;
    for (const auto& change : m_changes) {
        if (change.type() == Merger::Change::Type::Added && change.outcome() == Merger::Change::Outcome::None) {
            added.insert(change.uuid());
        }
    }
    const auto* sourceRoot = m_sourceDatabase->rootGroup();
    const auto* targetRoot = m_targetDatabase->rootGroup();
    // Your group in the same place as an incoming group: by UUID, the root, or its twin
    auto yoursFor = [&](const Group* incoming) -> const Group* {
        if (incoming == sourceRoot) {
            return targetRoot;
        }
        if (const auto* group = targetRoot->findGroupByUuid(incoming->uuid())) {
            return group;
        }
        return m_twinGroups.value(incoming->uuid());
    };

    // Parents come before their children, so a twin inside a twin is found too
    for (const auto* group : sourceRoot->groupsRecursive(false)) {
        if (!added.contains(group->uuid()) || !group->parentGroup()) {
            continue;
        }
        const auto* yoursParent = yoursFor(group->parentGroup());
        if (!yoursParent) {
            continue;
        }
        const auto name = withoutCloneSuffix(group->name());
        for (const auto* child : yoursParent->children()) {
            // Your group must not be in incoming itself: then incoming has both, and they aren't twins
            if (withoutCloneSuffix(child->name()) == name && !sourceRoot->findGroupByUuid(child->uuid())) {
                m_twinGroups.insert(group->uuid(), child);
                break;
            }
        }
    }

    // Inside a twin pair: entries with the same title
    for (auto it = m_twinGroups.cbegin(); it != m_twinGroups.cend(); ++it) {
        const auto* incomingGroup = sourceRoot->findGroupByUuid(it.key());
        if (!incomingGroup) {
            continue;
        }
        for (const auto* entry : incomingGroup->entries()) {
            if (!added.contains(entry->uuid())) {
                continue;
            }
            const auto title = withoutCloneSuffix(entry->title());
            for (const auto* yours : it.value()->entries()) {
                if (withoutCloneSuffix(yours->title()) == title && !sourceRoot->findEntryByUuid(yours->uuid())) {
                    m_duplicateEntries.insert(entry->uuid(), yours);
                    break;
                }
            }
        }
    }

    // Twin groups and possible duplicates start unticked: yours stays as it is unless you choose otherwise.
    // Nothing inside an unticked new group can be added, so its contents are unticked too
    for (int index = 0; index < m_changes.size(); ++index) {
        const auto& change = m_changes[index];
        if (change.type() == Merger::Change::Type::Added
            && (m_twinGroups.contains(change.uuid()) || m_duplicateEntries.contains(change.uuid()))) {
            setTicked(index, false);
        }
    }
}

void MergeDialog::setupSelection()
{
    // Default ticks: everything a merge did before; conflicts (yours kept) aren't ticked
    m_ticked.clear();
    m_newParentRow.fill(-1, m_changes.size());
    m_newGroupContents.clear();
    m_deletedParentRow.fill(-1, m_changes.size());
    m_deletedGroupContents.clear();
    QHash<QUuid, int> newGroupRows;
    QHash<QUuid, int> deletedGroupRows;
    for (int index = 0; index < m_changes.size(); ++index) {
        const auto& change = m_changes[index];
        m_ticked << change.tickedByDefault();
        if (change.type() == Merger::Change::Type::Added && change.isGroup()) {
            newGroupRows.insert(change.uuid(), index);
        }
        if (change.type() == Merger::Change::Type::Deleted && change.isGroup()) {
            deletedGroupRows.insert(change.uuid(), index);
        }
    }
    // Deletions inside a deleted group: find the nearest deleted group above each one (in yours)
    for (int index = 0; index < m_changes.size(); ++index) {
        const auto& change = m_changes[index];
        if (change.type() != Merger::Change::Type::Deleted || !m_targetDatabase) {
            continue;
        }
        const Group* parent = nullptr;
        if (change.isGroup()) {
            if (const auto* group = m_targetDatabase->rootGroup()->findGroupByUuid(change.uuid())) {
                parent = group->parentGroup();
            }
        } else if (const auto* entry = m_targetDatabase->rootGroup()->findEntryByUuid(change.uuid())) {
            parent = entry->group();
        }
        for (; parent; parent = parent->parentGroup()) {
            if (const auto it = deletedGroupRows.constFind(parent->uuid()); it != deletedGroupRows.constEnd()) {
                m_deletedParentRow[index] = it.value();
                m_deletedGroupContents[it.value()] << index;
                break;
            }
        }
    }
    // Added items inside a new group depend on it: find the nearest new group above each one
    for (int index = 0; index < m_changes.size(); ++index) {
        const auto& change = m_changes[index];
        if (change.type() != Merger::Change::Type::Added || !m_sourceDatabase) {
            continue;
        }
        const Group* parent = nullptr;
        if (change.isGroup()) {
            if (const auto* group = m_sourceDatabase->rootGroup()->findGroupByUuid(change.uuid())) {
                parent = group->parentGroup();
            }
        } else if (const auto* entry = m_sourceDatabase->rootGroup()->findEntryByUuid(change.uuid())) {
            parent = entry->group();
        }
        for (; parent; parent = parent->parentGroup()) {
            if (const auto it = newGroupRows.constFind(parent->uuid()); it != newGroupRows.constEnd()) {
                m_newParentRow[index] = it.value();
                m_newGroupContents[it.value()] << index;
                break;
            }
        }
    }
}

void MergeDialog::setTicked(int index, bool ticked)
{
    if (index < 0 || index >= m_ticked.size() || m_ticked[index] == ticked) {
        return;
    }
    m_ticked[index] = ticked;
    // Show it in the table (rows may be sorted, so find the row by its change index)
    const int column = columnIndex(MergeDialogColumns::Selected);
    for (int row = 0; row < m_ui->changeTable->rowCount(); ++row) {
        auto* item = m_ui->changeTable->item(row, column);
        if (item && item->data(ChangeIndexRole).toInt() == index) {
            item->setCheckState(ticked ? Qt::Checked : Qt::Unchecked);
            showTick(row, ticked);
            break;
        }
    }
    if (ticked) {
        // Something inside a new group needs that group
        setTicked(m_newParentRow.value(index, -1), true);
        // Deleting a group deletes everything inside it
        for (int inside : m_deletedGroupContents.value(index)) {
            setTicked(inside, true);
        }
    } else {
        // Without the new group, nothing inside it can be added
        for (int inside : m_newGroupContents.value(index)) {
            setTicked(inside, false);
        }
        // Keeping something inside a deleted group keeps the group too
        setTicked(m_deletedParentRow.value(index, -1), false);
    }
}

void MergeDialog::showTick(int row, bool ticked)
{
    // An unticked row is greyed out: it won't be merged. Warnings stay red
    const QBrush grey(palette().color(QPalette::Disabled, QPalette::Text));
    for (int column = 0; column < m_ui->changeTable->columnCount(); ++column) {
        auto* item = m_ui->changeTable->item(row, column);
        if (item && !item->data(WarningRole).toBool()) {
            item->setData(Qt::ForegroundRole, ticked ? QVariant() : QVariant(grey));
        }
    }
}

void MergeDialog::onChangeItemChanged(QTableWidgetItem* item)
{
    if (m_updatingTicks || !item || item->column() != columnIndex(MergeDialogColumns::Selected)) {
        return;
    }
    const QScopedValueRollback updating(m_updatingTicks, true);
    const int index = item->data(ChangeIndexRole).toInt();
    const bool ticked = item->checkState() == Qt::Checked;
    if (index >= 0 && index < m_ticked.size() && m_ticked[index] != ticked) {
        // Mark the change as not yet made, so setTicked updates the rows that depend on it
        m_ticked[index] = !ticked;
        setTicked(index, ticked);
    }
}

void MergeDialog::performMerge()
{
    // Merge only the ticked rows
    QHash<Merger::Change::Key, bool> selection;
    for (int index = 0; index < m_changes.size(); ++index) {
        selection.insert(m_changes[index].key(), m_ticked.value(index, true));
    }
    Merger merger(m_sourceDatabase.data(), m_targetDatabase.data());
    merger.setForcedMergeMode(Group::Synchronize);
    merger.setSelection(selection);
    auto changes = merger.merge();
    if (changes != m_changes) {
        qWarning("Merge results differed from the expected changes. Expected: %lld, Actual: %lld",
                 m_changes.size(),
                 changes.size());
    }

    emit databaseMerged(!changes.isEmpty());
    done(QDialog::Accepted);
}

void MergeDialog::cancelMerge()
{
    done(QDialog::Rejected);
}
