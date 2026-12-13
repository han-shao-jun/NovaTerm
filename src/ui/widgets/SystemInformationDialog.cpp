/**
 * @file   SystemInformationDialog.cpp
 * @brief  SSH 远端系统详细信息窗口实现。
 */
#include "SystemInformationDialog.h"
#include "DialogThemeHelper.h"

#include "ElaScrollArea.h"
#include "ElaScrollPageArea.h"
#include "ElaText.h"
#include "ElaTheme.h"
#include "service/LanguageManager.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QResizeEvent>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>

namespace {

using Rows = QList<QStringList>;

struct SystemInformation
{
    QStringList overview;
    Rows cpu;
    Rows gpu;
    Rows cpuUsage;
    Rows memory;
    Rows swap;
    Rows networks;
    Rows fileSystems;
};

// unitsPerMiB 指定一个 MiB 对应多少输入单位，避免先乘成字节导致整数溢出。
QString formatCapacity(const QString& value, quint64 unitsPerMiB)
{
    bool ok = false;
    const quint64 amount = value.toULongLong(&ok);
    if (!ok)
        return value.isEmpty() ? QStringLiteral("—") : value;
    // M/G 均表示字节容量，沿用 1024 进位；M 向下取整，G 保留两位小数。
    const quint64 unitsPerGiB = unitsPerMiB * 1024;
    if (amount >= unitsPerGiB)
        return QStringLiteral("%1G")
            .arg(static_cast<double>(amount) / unitsPerGiB, 0, 'f', 2);
    return QStringLiteral("%1M").arg(amount / unitsPerMiB);
}

QString formatKiB(const QString& value)
{
    return formatCapacity(value, 1024);
}

QString formatBytes(const QString& value)
{
    return formatCapacity(value, 1024ULL * 1024ULL);
}

QString dashIfEmpty(const QString& value)
{
    return value.trimmed().isEmpty() ? QStringLiteral("—") : value.trimmed();
}

QString formatDuration(const QString& secondsText)
{
    bool ok = false;
    qint64 seconds = secondsText.toLongLong(&ok);
    if (!ok || seconds < 0)
        return dashIfEmpty(secondsText);
    const qint64 days = seconds / 86'400;
    seconds %= 86'400;
    const qint64 hours = seconds / 3'600;
    const qint64 minutes = (seconds % 3'600) / 60;
    return SystemInformationDialog::tr("%1 d %2 h %3 min")
        .arg(days).arg(hours).arg(minutes);
}

SystemInformation parseInformation(const QByteArray& output)
{
    SystemInformation result;
    for (const QByteArray& rawLine : output.split('\n')) {
        const QList<QByteArray> fields = rawLine.split('\t');
        if (fields.isEmpty())
            continue;
        QStringList values;
        for (qsizetype index = 1; index < fields.size(); ++index)
            values.append(QString::fromUtf8(fields[index]).trimmed());

        if (fields[0] == "OV" && values.size() >= 8) {
            values[6] = formatDuration(values[6]);
            result.overview = values;
        } else if (fields[0] == "CPU" && values.size() >= 6) {
            if (!values[2].isEmpty())
                values[2].append(QStringLiteral(" MHz"));
            // /proc/cpuinfo 的 cache size 以 KB/kB 标记，实际单位为 KiB。
            const QStringList cacheFields = values[3].simplified().split(' ');
            if (cacheFields.size() == 2
                && cacheFields[1].compare(QLatin1String("KB"), Qt::CaseInsensitive) == 0)
                values[3] = formatKiB(cacheFields[0]);
            values[4] = QStringLiteral("%1 / %2")
                .arg(dashIfEmpty(values[4]), dashIfEmpty(values[5]));
            values.removeLast();
            result.cpu.append(values);
        } else if (fields[0] == "GPU" && values.size() >= 4) {
            result.gpu.append(values);
        } else if (fields[0] == "CPUUSE" && values.size() >= 6) {
            for (QString& value : values)
                value.append(QLatin1Char('%'));
            result.cpuUsage.append(values);
        } else if (fields[0] == "MEM" && values.size() >= 5) {
            result.memory.append({formatKiB(values[0]), formatKiB(values[1]),
                                  formatKiB(values[2]), values[3] + '%',
                                  formatKiB(values[4])});
        } else if (fields[0] == "SWAP" && values.size() >= 4) {
            result.swap.append({formatKiB(values[0]), formatKiB(values[1]),
                                formatKiB(values[2]), values[3] + '%'});
        } else if (fields[0] == "NET" && values.size() >= 5) {
            result.networks.append({values[0], formatBytes(values[1]),
                                    formatBytes(values[2]), values[3], values[4]});
        } else if (fields[0] == "FS" && values.size() >= 5) {
            result.fileSystems.append({values[0], formatKiB(values[1]),
                                       values[2], formatKiB(values[3]),
                                       values[4]});
        }
    }
    return result;
}

ElaText* createText(const QString& text, QWidget* parent,
                    bool bold = false, int pixelSize = 13)
{
    auto* label = new ElaText(text, parent);
    label->setTextPixelSize(pixelSize);
    QFont font = label->font();
    font.setBold(bold);
    label->setFont(font);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

void setTextIfChanged(ElaText* label, const QString& text)
{
    if (label && label->text() != text)
        label->setText(text);
}

class InformationCard final : public ElaScrollPageArea
{
public:
    explicit InformationCard(const QString& title, QWidget* parent = nullptr)
        : ElaScrollPageArea(parent)
    {
        // ElaScrollPageArea 面向设置页默认固定为 75 高；详情卡片按内容自适应。
        setMinimumHeight(0);
        setMaximumHeight(QWIDGETSIZE_MAX);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(14, 12, 14, 12);
        layout->setSpacing(10);
        _titleLabel = createText(title, this, true, 14);
        layout->addWidget(_titleLabel);
        _body = new QVBoxLayout;
        _body->setContentsMargins(0, 0, 0, 0);
        _body->setSpacing(6);
        layout->addLayout(_body);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    }

    void setTitle(const QString& title) { setTextIfChanged(_titleLabel, title); }
    QVBoxLayout* body() const noexcept { return _body; }

private:
    ElaText* _titleLabel{nullptr};
    QVBoxLayout* _body{nullptr};
};

struct TableSection
{
    InformationCard* card{nullptr};
    QWidget* table{nullptr};
    QGridLayout* grid{nullptr};
    QList<ElaText*> headers;
    ElaText* emptyLabel{nullptr};
    bool emptyVisible{false};
    QList<QList<ElaText*>> cells;

    void init(const QString& title, const QStringList& columnHeaders, QWidget* parent)
    {
        card = new InformationCard(title, parent);
        table = new QWidget(card);
        grid = new QGridLayout(table);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(18);
        grid->setVerticalSpacing(8);
        for (qsizetype column = 0; column < columnHeaders.size(); ++column) {
            auto* header = createText(columnHeaders[column], table, true, 12);
            headers.append(header);
            grid->addWidget(header, 0, int(column));
            grid->setColumnStretch(int(column), 1);
        }
        emptyLabel = createText(QStringLiteral("—"), table);
        emptyLabel->hide();
        card->body()->addWidget(table);
    }

    void retranslate(const QString& title, const QStringList& columnHeaders)
    {
        card->setTitle(title);
        const qsizetype count = (std::min)(headers.size(), columnHeaders.size());
        for (qsizetype column = 0; column < count; ++column)
            setTextIfChanged(headers[column], columnHeaders[column]);
    }

    void updateRows(const Rows& rows, bool pending)
    {
        const int columnCount = int(headers.size());
        if (rows.isEmpty()) {
            trimRowsTo(0);
            setTextIfChanged(emptyLabel, pending
                ? QStringLiteral("—")
                : SystemInformationDialog::tr("No data"));
            if (!emptyVisible) {
                grid->addWidget(emptyLabel, 1, 0, 1, columnCount);
                emptyLabel->show();
                emptyVisible = true;
            }
            return;
        }
        if (emptyVisible) {
            grid->removeWidget(emptyLabel);
            emptyLabel->hide();
            emptyVisible = false;
        }
        while (cells.size() < rows.size()) {
            const int rowIndex = int(cells.size());
            QList<ElaText*> rowWidgets;
            rowWidgets.reserve(columnCount);
            for (int column = 0; column < columnCount; ++column) {
                auto* cell = createText(QStringLiteral("—"), table);
                grid->addWidget(cell, rowIndex + 1, column);
                if (table->isVisible())
                    cell->show();
                rowWidgets.append(cell);
            }
            cells.append(std::move(rowWidgets));
        }
        trimRowsTo(rows.size());
        for (qsizetype row = 0; row < rows.size(); ++row) {
            for (qsizetype column = 0; column < headers.size(); ++column) {
                const QString value = column < rows[row].size()
                    ? dashIfEmpty(rows[row][column])
                    : QStringLiteral("—");
                setTextIfChanged(cells[row][column], value);
            }
        }
    }

    void trimRowsTo(qsizetype targetCount)
    {
        while (cells.size() > targetCount) {
            const auto rowWidgets = cells.takeLast();
            for (ElaText* cell : rowWidgets) {
                grid->removeWidget(cell);
                delete cell;
            }
        }
    }
};

} // namespace

struct SystemInformationDialog::Widgets
{
    InformationCard* overviewCard{nullptr};
    std::array<ElaText*, 8> overviewKeys{};
    std::array<ElaText*, 8> overviewValues{};
    TableSection cpu;
    TableSection gpu;
    TableSection cpuUsage;
    TableSection memory;
    TableSection swap;
    TableSection networks;
    TableSection fileSystems;
    std::array<InformationCard*, 8> allCards{};
};

SystemInformationDialog::SystemInformationDialog(
    const QString& sessionName, QWidget* parent)
    : ElaDialog(parent)
    , _sessionName(sessionName)
    , _widgets(std::make_unique<Widgets>())
{
    setAttribute(Qt::WA_DeleteOnClose);
    setIsStayTop(false);
    setWindowTitle(tr("System information — %1").arg(_sessionName));
    setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);
    setMinimumSize(640, 420);
    NovaTerm::Ui::clampDialogToScreen(this, QSize(1100, 760));

    auto* root = new QVBoxLayout(this);
    // ElaAppBar 已通过窗口 contentsMargins 预留标题栏高度，此处无需重复加顶边距。
    root->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new ElaScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // ElaScrollArea 默认隐藏两个滚动条；系统信息窗口要求滚动条可见，必须覆盖。
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    root->addWidget(scroll);
    _scroll = scroll;

    auto* content = new QWidget(scroll);
    _contentLayout = new QVBoxLayout(content);
    _contentLayout->setContentsMargins(12, 12, 12, 12);
    _contentLayout->setSpacing(10);
    scroll->setWidget(content);

    buildCards();

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) {
        retranslateUi();
        populate(_lastOutput, _pending);
    });
    connect(eTheme, &ElaTheme::themeModeChanged, this,
            [this](ElaThemeType::ThemeMode) {
        for (InformationCard* card : _widgets->allCards) {
            if (card)
                card->update();
        }
        update();
    });
    populate({}, true);
}

SystemInformationDialog::~SystemInformationDialog() = default;

void SystemInformationDialog::buildCards()
{
    auto& w = *_widgets;
    QWidget* const content = _scroll->widget();
    w.overviewCard = new InformationCard(tr("Overview"), content);
    auto* overviewGrid = new QGridLayout;
    overviewGrid->setHorizontalSpacing(18);
    overviewGrid->setVerticalSpacing(8);
    const QStringList labels{
        tr("Operating system"), tr("Kernel version"),
        tr("Host name"), tr("IP"),
        tr("Load"), tr("Architecture"),
        tr("Uptime"), tr("Connection")
    };
    for (int index = 0; index < int(w.overviewKeys.size()); ++index) {
        const int row = index / 2;
        const int pair = index % 2;
        w.overviewKeys[std::size_t(index)] =
            createText(labels[index], w.overviewCard, true, 12);
        w.overviewValues[std::size_t(index)] =
            createText(QStringLiteral("—"), w.overviewCard);
        overviewGrid->addWidget(w.overviewKeys[std::size_t(index)], row, pair * 2);
        overviewGrid->addWidget(w.overviewValues[std::size_t(index)], row, pair * 2 + 1);
        overviewGrid->setColumnStretch(pair * 2 + 1, 1);
    }
    w.overviewCard->body()->addLayout(overviewGrid);
    _contentLayout->addWidget(w.overviewCard);

    w.cpu.init(tr("CPU"), {tr("Name"), tr("Cores"), tr("Frequency"),
                           tr("Cache"), tr("Vendor / BogoMIPS")}, content);
    _contentLayout->addWidget(w.cpu.card);

    w.gpu.init(tr("GPU"), {tr("Name"), tr("Vendor"), tr("Driver"),
                           tr("Memory")}, content);
    _contentLayout->addWidget(w.gpu.card);

    w.cpuUsage.init(tr("CPU usage"), {tr("User"), tr("System"), tr("Nice"),
                                      tr("Idle"), tr("IO wait"),
                                      tr("IRQ / SoftIRQ / Steal")}, content);
    _contentLayout->addWidget(w.cpuUsage.card);

    auto* memoryRow = new QWidget(content);
    auto* memoryLayout = new QHBoxLayout(memoryRow);
    memoryLayout->setContentsMargins(0, 0, 0, 0);
    memoryLayout->setSpacing(10);
    w.memory.init(tr("Memory"),
                  {tr("Total"), tr("Used"), tr("Available"),
                   tr("Usage"), tr("Cache")}, memoryRow);
    w.swap.init(tr("Swap"),
                {tr("Total"), tr("Used"), tr("Free"), tr("Usage")}, memoryRow);
    memoryLayout->addWidget(w.memory.card, 1);
    memoryLayout->addWidget(w.swap.card, 1);
    _contentLayout->addWidget(memoryRow);

    w.networks.init(tr("Network interfaces"),
                    {tr("Name"), tr("Sent"), tr("Received"),
                     tr("Send speed"), tr("Receive speed")}, content);
    _contentLayout->addWidget(w.networks.card);

    w.fileSystems.init(tr("Filesystems"),
                       {tr("Name"), tr("Size"), tr("Used"),
                        tr("Available"), tr("Mount point")}, content);
    _contentLayout->addWidget(w.fileSystems.card);

    _contentLayout->addStretch();
    w.allCards = {{w.overviewCard, w.cpu.card, w.gpu.card, w.cpuUsage.card,
                   w.memory.card, w.swap.card, w.networks.card, w.fileSystems.card}};
}

void SystemInformationDialog::retranslateUi()
{
    auto& w = *_widgets;
    setWindowTitle(tr("System information — %1").arg(_sessionName));
    w.overviewCard->setTitle(tr("Overview"));
    const QStringList labels{
        tr("Operating system"), tr("Kernel version"),
        tr("Host name"), tr("IP"),
        tr("Load"), tr("Architecture"),
        tr("Uptime"), tr("Connection")
    };
    for (int index = 0; index < int(w.overviewKeys.size()); ++index)
        setTextIfChanged(w.overviewKeys[std::size_t(index)], labels[index]);

    w.cpu.retranslate(tr("CPU"), {tr("Name"), tr("Cores"), tr("Frequency"),
                                  tr("Cache"), tr("Vendor / BogoMIPS")});
    w.gpu.retranslate(tr("GPU"), {tr("Name"), tr("Vendor"), tr("Driver"),
                                  tr("Memory")});
    w.cpuUsage.retranslate(tr("CPU usage"), {tr("User"), tr("System"), tr("Nice"),
                                             tr("Idle"), tr("IO wait"),
                                             tr("IRQ / SoftIRQ / Steal")});
    w.memory.retranslate(tr("Memory"),
                         {tr("Total"), tr("Used"), tr("Available"),
                          tr("Usage"), tr("Cache")});
    w.swap.retranslate(tr("Swap"),
                       {tr("Total"), tr("Used"), tr("Free"), tr("Usage")});
    w.networks.retranslate(tr("Network interfaces"),
                           {tr("Name"), tr("Sent"), tr("Received"),
                            tr("Send speed"), tr("Receive speed")});
    w.fileSystems.retranslate(tr("Filesystems"),
                              {tr("Name"), tr("Size"), tr("Used"),
                               tr("Available"), tr("Mount point")});
}

void SystemInformationDialog::populate(const QByteArray& output, bool pending)
{
    _lastOutput = output;
    _pending = pending;
    const SystemInformation info = parseInformation(output);
    auto& w = *_widgets;
    for (int index = 0; index < int(w.overviewValues.size()); ++index) {
        const QString value = index < info.overview.size()
            ? dashIfEmpty(info.overview[index])
            : QStringLiteral("—");
        setTextIfChanged(w.overviewValues[std::size_t(index)], value);
    }
    w.cpu.updateRows(info.cpu, _pending);
    w.gpu.updateRows(info.gpu, _pending);
    w.cpuUsage.updateRows(info.cpuUsage, _pending);
    w.memory.updateRows(info.memory, _pending);
    w.swap.updateRows(info.swap, _pending);
    w.networks.updateRows(info.networks, _pending);
    w.fileSystems.updateRows(info.fileSystems, _pending);
    updateContentHeight();
}

void SystemInformationDialog::resizeEvent(QResizeEvent* event)
{
    ElaDialog::resizeEvent(event);
    updateContentHeight();
    // 滚动区视口会在随后完成布局，按最终宽度重算，避免首次显示留下旧高度。
    QTimer::singleShot(0, this, &SystemInformationDialog::updateContentHeight);
}

void SystemInformationDialog::updateContentHeight()
{
    if (!_scroll || !_contentLayout)
        return;
    QWidget* const content = _scroll->widget();
    if (!content)
        return;
    _contentLayout->activate();
    const int width = std::max(1, _scroll->viewport()->width());
    // 卡片里的标签开了 word-wrap，布局的 minimumSizeHint() 按极窄宽度估算，
    // 会让滚动区把内容设得远高于实际需要 —— 表现为可以往下滚出大片空白。
    // 用 heightForWidth（按真实视口宽度）算出需要的高度并作为内容最小高度，
    // 滚动范围就与实际内容一致；视口更高时内容仍被拉伸填满，不会出现滚动条。
    int needed = content->heightForWidth(width);
    if (needed <= 0)
        needed = content->sizeHint().height();
    content->setMinimumHeight(needed);
}
