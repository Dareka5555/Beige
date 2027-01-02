#include "qt_singlekeyseqedit.hpp"
#include "qt_util.hpp"

#include <QLineEdit>

/*
        This subclass of QKeySequenceEdit restricts the input to only a single
        shortcut instead of an unlimited number with a fixed timeout.
*/

singleKeySequenceEdit::singleKeySequenceEdit(QWidget *parent)
    : QKeySequenceEdit(parent)
{
#ifdef __HAIKU__
    /* Qt writes the keys with its own names, which are not those on the keyboard here. */
    if (auto *edit = findChild<QLineEdit *>()) {
        connect(edit, &QLineEdit::textChanged, this, [this, edit](const QString &text) {
            const QString shown = util::shortcutText(keySequence());
            if (!text.isEmpty() && (text != shown))
                edit->setText(shown);
        });
    }
#endif
}

void
singleKeySequenceEdit::keyPressEvent(QKeyEvent *event)
{
    QKeySequenceEdit::keyPressEvent(event);
    if (this->keySequence().count() > 0) {
        QKeySequenceEdit::setKeySequence(this->keySequence());

        // This could have unintended consequences since it will happen
        // every single time the user presses a key.
        emit editingFinished();
    }
}