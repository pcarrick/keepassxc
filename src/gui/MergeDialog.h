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

#ifndef KEEPASSX_MERGEDIALOG_H
#define KEEPASSX_MERGEDIALOG_H

#include "core/Merger.h"

#include <QDialog>
#include <QMenu>

namespace Ui
{
    class MergeDialog;
}

class Database;

class QTableWidgetItem;
class MergeDialog : public QDialog
{
    Q_OBJECT

public:
    /**
     * Merge source into copy of target and display changes.
     * On user confirmation, merge source into target.
     */
    explicit MergeDialog(QSharedPointer<Database> source, QSharedPointer<Database> target, QWidget* parent = nullptr);
    /**
     * Display given changes.
     */
    explicit MergeDialog(const Merger::ChangeList& changes, QWidget* parent = nullptr);
    ~MergeDialog() override;

    // The color of warnings: the history limit warning and conflicts
    static QColor warningColor();

protected:
    void hideEvent(QHideEvent* event) override;

signals:
    // Signal will be emitted when a normal merge operation has been performed.
    void databaseMerged(bool databaseChanged);

private slots:
    void performMerge();
    void cancelMerge();

private:
    enum class MergeDialogColumns
    {
        Selected,
        Group,
        Title,
        Uuid,
        Type,
        Outcome,
        TargetTime,
        SourceTime,
        Details
    };
    static QVector<MergeDialogColumns> columns();
    static int columnIndex(MergeDialogColumns column);
    static QString columnName(MergeDialogColumns column);
    QString cellValue(const Merger::Change& change, MergeDialogColumns column) const;
    // What happens and which side wins, for the Outcome column and the pane title
    QString outcomeText(const Merger::Change& change) const;
    static bool isColumnHiddenByDefault(MergeDialogColumns column);

    void setupChangeTable();
    void updateChangeTable();

    // Comparison pane under the table: both versions of the selected change, field by field
    void setupComparePane();
    void onChangeSelected();
    void updateComparePane();
    void applyHistoryOnlyFilter();

    QScopedPointer<Ui::MergeDialog> m_ui;
    QScopedPointer<QMenu> m_headerContextMenu;

    Merger::ChangeList m_changes;
    // Per change (same order as m_changes): ticked = merge it
    QVector<bool> m_ticked;
    // Per change: the row of the new group it goes into (-1 if none), and each new group's rows inside it
    QVector<int> m_newParentRow;
    QHash<int, QList<int>> m_newGroupContents;
    // Per change: the row of the deleted group it is in (-1 if none), and each deleted group's rows inside it
    QVector<int> m_deletedParentRow;
    QHash<int, QList<int>> m_deletedGroupContents;
    bool m_updatingTicks = false;
    void setupSelection();
    void setTicked(int index, bool ticked);
    void showTick(int row, bool ticked);
    void onChangeItemChanged(QTableWidgetItem* item);
    QSharedPointer<Database> m_sourceDatabase;
    QSharedPointer<Database> m_targetDatabase;

    // Possible duplicates: items new to yours (UUID) that match one of yours by name, keyed by the incoming
    // UUID. A twin group has the same name as one of your groups in the same place; inside a twin pair, an
    // entry with the same title as one of yours is a possible duplicate. " - Clone" is ignored in names
    QHash<QUuid, const Group*> m_twinGroups;
    QHash<QUuid, const Entry*> m_duplicateEntries;
    void findDuplicates();
    // The Outcome is a warning, shown in red: a same-time conflict, a twin group or a possible duplicate
    bool isWarningOutcome(const Merger::Change& change) const;
};

#endif // KEEPASSX_MERGEDIALOG_H
