#include "ui/detail/message_state.hpp"
#include "ui/icons.hpp"

#include <QScrollBar>
#include <QShortcut>

void MessagePane::State::setupList() {
    bar->setObjectName("searchBar");
    auto line = new QHBoxLayout(bar);
    line->setContentsMargins(18, 8, 14, 8);
    line->addWidget(title);
    query->setPlaceholderText("Найти сообщение");
    query->setClearButtonEnabled(true);
    line->addWidget(query, 1);
    line->addStretch(0);
    auto close = tool("x", "Вернуться к переписке");
    line->addWidget(close);
    connect(close, &QToolButton::clicked, this, [this] { showView(View::Chat); });
    auto escape = new QShortcut(QKeySequence(Qt::Key_Escape), bar);
    connect(escape, &QShortcut::activated, this, [this] { showView(View::Chat); });
    bar->hide();
    debounce.setSingleShot(true);
    connect(query, &QLineEdit::textChanged, this, [this] {
        if (mode != View::Search)
            return;
        debounce.stop();
        results.clear();
        loading = !query->text().trimmed().isEmpty();
        refresh();
        if (loading)
            debounce.start(300);
    });
    connect(query, &QLineEdit::returnPressed, this, [this] {
        if (!query->text().trimmed().isEmpty())
            debounce.start(0);
    });
    connect(&debounce, &QTimer::timeout, this, [this] {
        wait.start(15000);
        emit pane->request({{"type", "search"}, {"channel", current()}, {"query", query->text().trimmed()}});
    });

    auto canvas = new QWidget;
    canvas->setObjectName("messages");
    scroll->setObjectName("messageScroll");
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(canvas);
    canvas->setLayout(list);
    list->setSizeConstraint(QLayout::SetMinimumSize);
    list->setContentsMargins(0, 8, 0, 8);
    list->setSpacing(0);
    list->addStretch(1);
    older->setObjectName("older");
    older->setIcon(icon("chevron-up"));
    older->hide();
    list->addWidget(older, 0, Qt::AlignHCenter);
    auto zero = new QVBoxLayout(empty);
    zero->setContentsMargins(20, 12, 20, 12);
    zero->setSpacing(8);
    zero->addStretch();
    emptyIcon->setFixedSize(64, 64);
    emptyIcon->setAlignment(Qt::AlignCenter);
    emptyIcon->setStyleSheet("background:#39334e;border-radius:22px");
    zero->addWidget(emptyIcon, 0, Qt::AlignHCenter);
    emptyTitle->setWordWrap(true);
    emptyTitle->setAlignment(Qt::AlignCenter);
    emptyText->setWordWrap(true);
    emptyText->setAlignment(Qt::AlignCenter);
    zero->addWidget(emptyTitle);
    zero->addWidget(emptyText);
    zero->addStretch();
    list->addWidget(empty, 1);
    list->addStretch(0);
    newer->setObjectName("newer");
    newer->setIcon(icon("chevron-down", "#211d2b"));
    newer->hide();
    connect(older, &QPushButton::clicked, this, [this] {
        if (more && !loading && !history.isEmpty())
            load(history.firstKey());
    });
    connect(newer, &QPushButton::clicked, this, [this] { scrollBottom(); });

    auto sb = scroll->verticalScrollBar();
    connect(sb, &QScrollBar::valueChanged, this, [this, sb](int y) {
        if (moving)
            return;
        stayDown = sb->maximum() - y <= 16;
        if (stayDown)
            unread = 0;
        if (unread == 0)
            newer->setText("Вниз");
        newer->setVisible(!stayDown);
        if (y == 0 && !stayDown && mode == View::Chat && more && !loading && !history.isEmpty())
            load(history.firstKey());
    });
    auto reposition = [this, sb] {
        moving = true;
        if (stayDown)
            sb->setValue(sb->maximum());
        else if (auto row = rows.value(anchor))
            sb->setValue(row->y() - offset);
        moving = false;
    };
    connect(sb, &QScrollBar::rangeChanged, this, [reposition] { reposition(); });
    settle.setSingleShot(true);
    connect(&settle, &QTimer::timeout, this, [this, reposition] {
        reposition();
        anchor = 0;
    });
    wait.setSingleShot(true);
    connect(&wait, &QTimer::timeout, this, [this] {
        loading = false;
        showEmpty();
        emit pane->notice("Сервер не ответил. Откройте канал ещё раз.");
    });
}

void MessagePane::State::showView(View next) {
    mode = next;
    results.clear();
    debounce.stop();
    wait.stop();
    loading = false;
    bar->setVisible(next != View::Chat);
    title->setText(next == View::Pins ? "Закреплённые сообщения" : "Поиск");
    query->setVisible(next == View::Search);
    composer->setVisible(next == View::Chat);
    scrollBottom();
    if (next == View::Search) {
        query->clear();
        query->setFocus();
    } else if (next == View::Pins) {
        loading = true;
        wait.start(15000);
        emit pane->request({{"type", "pins"}, {"channel", current()}});
    } else {
        input->setFocus();
    }
    refresh(QSet<int>(rows.keyBegin(), rows.keyEnd()));
}

void MessagePane::State::load(int before) {
    loading = true;
    showEmpty();
    wait.start(15000);
    emit pane->request({{"type", "history"}, {"channel", current()}, {"before", before}});
}

void MessagePane::State::scrollBottom() {
    unread = 0;
    newer->hide();
    stayDown = true;
    anchor = 0;
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
}

void MessagePane::State::rememberPosition() {
    if (stayDown || anchor)
        return;
    auto y = scroll->verticalScrollBar()->value();
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        const auto* row = it.value();
        if (row->geometry().bottom() >= y) {
            anchor = it.key();
            offset = row->y() - y;
            break;
        }
    }
}

void MessagePane::State::refresh(QSet<int> changed) {
    rememberPosition();
    for (auto it = rows.begin(); it != rows.end();) {
        if (items().contains(it.key())) {
            ++it;
            continue;
        }
        auto* row = it.value();
        list->removeWidget(row);
        row->hide();
        row->deleteLater();
        days.remove(it.key());
        it = rows.erase(it);
    }
    showEmpty();
    int index = 3;
    QDate previous;
    for (auto it = items().cbegin(); it != items().cend(); ++it, ++index) {
        const auto id = it.key();
        const auto date = sentAt(it.value()).date();
        const auto divider = date == previous ? QDate() : date;
        previous = date;
        if (auto* old = rows.value(id)) {
            if (!changed.contains(id) && !changed.contains(it.value()["reply"].toInt()) &&
                days.value(id) == divider)
                continue;
            list->removeWidget(old);
            old->hide();
            old->deleteLater();
        }
        auto* row = makeRow(it.value(), divider.isValid());
        rows[id] = row;
        days[id] = divider;
        list->insertWidget(index, row);
    }
    settle.start(40);
}

void MessagePane::State::showEmpty() {
    older->setVisible(mode == View::Chat && more && !history.isEmpty());
    older->setEnabled(!loading);
    older->setText(loading ? "Загрузка…" : "Показать предыдущие сообщения");
    const bool zero = items().isEmpty();
    list->setStretch(0, !zero && mode == View::Chat ? 1 : 0);
    list->setStretch(list->count() - 1, !zero && mode != View::Chat ? 1 : 0);
    empty->setVisible(zero);
    if (!zero)
        return;
    QString symbol = dm() ? "circle-user-round" : "hash";
    QString text = dm() ? "Личная переписка" : "Здесь пока тихо";
    QString help =
        dm() ? "Здесь только вы и " + channel["name"].toString() : "Напишите первое сообщение в этом канале";
    if (mode == View::Pins) {
        symbol = "pin";
        text = "Нет закреплённых сообщений";
        help = "Здесь появятся важные сообщения из чата";
    } else if (mode == View::Search) {
        symbol = "search";
        text = query->text().trimmed().isEmpty() ? "Поиск по переписке" : "Совпадений нет";
        help = "Введите фрагмент сообщения в строке поиска";
    } else if (!current()) {
        text = "Выберите канал";
        help.clear();
    }
    emptyIcon->setPixmap(icon(symbol, "#bbaaff", 32).pixmap(32, 32));
    emptyTitle->setText(loading ? "Загрузка…" : text);
    emptyText->setText(loading ? "" : help);
}
