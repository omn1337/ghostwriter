/*
 * SPDX-FileCopyrightText: 2026 ghostwriter contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef THESAURUS_DIALOG_H
#define THESAURUS_DIALOG_H

#include <QDialog>
#include <QScopedPointer>

class QPlainTextEdit;

namespace ghostwriter
{

class ThesaurusDialogPrivate;

/**
 * Looks up synonyms/antonyms via API Ninjas and optionally replaces the editor selection.
 */
class ThesaurusDialog : public QDialog
{
    Q_OBJECT
    Q_DECLARE_PRIVATE(ThesaurusDialog)

public:
    /**
     * @param editor Editor whose selection is replaced; selection span is captured now.
     * @param lookupWord Single word to query (already validated).
     */
    ThesaurusDialog(QPlainTextEdit *editor, const QString &lookupWord, QWidget *parent = nullptr);

    ~ThesaurusDialog() override;

private:
    QScopedPointer<ThesaurusDialogPrivate> d_ptr;
};
}

#endif
