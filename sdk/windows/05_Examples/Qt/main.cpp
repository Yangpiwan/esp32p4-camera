// Qt Widgets 使用同一线程加载 Windows DLL、打开相机、读回并显示参数。
// 默认只打开模拟设备。示例不接收视频，实际接入可附加已有的 DirectShow 源。
#include "SC2336_Camera.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDebug>
#include <QDir>
#include <QHBoxLayout>
#include <cstring>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QLibrary>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace {
// decltype 复用头文件的 cdecl 签名。动态查找允许 MSVC 与 MinGW 读同一套导出名。
#define API_LIST(X) X(Version) X(ErrorText) X(Open) X(OpenDemo) X(Close) X(IsDemo) \
    X(GetRange) X(Get) X(Set) X(SetAuto) X(GetTemperature) X(GetVoltage) X(GetCurrent) \
    X(GetPersistence) X(GetRGB) X(SetRGB) X(SetColorEnabled) X(GetLastSaturation) \
    X(ResetPage) X(ToSlider) X(FromSlider)

struct Api {
    QLibrary lib;
    CameraHandle h = nullptr;
#define MEMBER(n) decltype(&Camera_##n) n = nullptr;
    API_LIST(MEMBER)
#undef MEMBER

    // 限定 DLL 路径，未找到、版本过低、接口缺失时停止。
    bool load()
    {
        const QString path = QDir(QCoreApplication::applicationDirPath()).filePath("SC2336_Camera.dll");
        lib.setFileName(path);
        if (!QFileInfo::exists(path) || !lib.load()) {
            qCritical().noquote() << "Cannot load" << path << lib.errorString();
            return false;
        }
#define IMPORT(n) n = reinterpret_cast<decltype(n)>(lib.resolve("Camera_" #n)); \
    if (!n) { qCritical() << "Missing export Camera_" #n; return false; }
        API_LIST(IMPORT)
#undef IMPORT
        if ((Version() >> 16) != 1 || Version() < 0x00010600u) {
            qCritical() << "Expected SC2336 ABI 1, SDK 1.6 or later";
            return false;
        }
        return true;
    }

    int close()
    {
        if (!h) return CAM_OK;
        const int rc = Close(h);
        h = nullptr;
        return rc;
    }
    ~Api() { close(); }
};
#undef API_LIST

struct Row {
    QLabel *value = nullptr;
    QSlider *slider = nullptr;
    QCheckBox *mode = nullptr;
    CameraRange range{};
    int32_t raw = 0;
    bool valid = false;
};

// 所有存入相机的值先经过 DLL。程序显示原始读数，自动控制的滑条停在中点。
class Panel : public QWidget {
    Api &api;
    Row rows[CAM_CONTROL_COUNT];
    QCheckBox *color = new QCheckBox("彩色");
    QCheckBox *low = new QCheckBox("低亮度补偿");
    QComboBox *frequency = new QComboBox;
    QLabel *status = new QLabel("无读数的项目显示为 —");
    QLabel *metrics = new QLabel;
    QSpinBox *rgb[3]{};
    QTimer poll;
    bool refreshing = false;
    QPushButton *applyRgb = new QPushButton("应用 RGB");
    int result = CAM_OK;
    int ticks = 0;

    // 数值更新、滑条回中和刷新都不能触发隐式 SET。
    void finish(int rc)
    {
        result = rc;
        status->setText(rc == CAM_OK ? "已回读" :
            QString("操作失败  %1  %2").arg(rc).arg(QString::fromUtf8(api.ErrorText(rc))));
        status->setStyleSheet(rc == CAM_OK ? "color:#006b61" : "color:#a33121");
        refresh(true);
    }

    void addRow(QGridLayout *layout, int id, const char *label)
    {
        Row &r = rows[id];
        const int n = layout->rowCount();
        r.slider = new QSlider(Qt::Horizontal);
        r.slider->setRange(0, 100);
        r.slider->setTracking(false); // 拖动松开时再提交，避免每个像素都发 USB 请求。
        r.value = new QLabel;
        r.value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        r.value->setMinimumWidth(80);
        layout->addWidget(new QLabel(QString::fromUtf8(label)), n, 0);
        layout->addWidget(r.slider, n, 1);
        layout->addWidget(r.value, n, 2);
        if (id == CAM_WB || id == CAM_EXPOSURE) {
            r.mode = new QCheckBox("自动");
            layout->addWidget(r.mode, n, 3);
            connect(r.mode, &QCheckBox::clicked, this, [this,id](bool on) {
                finish(api.SetAuto(api.h,id,on));
            });
        }
        connect(r.slider, &QSlider::valueChanged, this, [this,id](int pos) {
            if (refreshing) return;
            int32_t raw = 0;
            const int rc = api.FromSlider(api.h,id,pos,&raw);
            finish(rc == CAM_OK ? api.Set(api.h,id,raw) : rc);
        });
    }

    // 能力缺失或读回失败时禁用相应行，不回显旧数字。
    void readRow(int id)
    {
        Row &r = rows[id];
        if (r.slider->isSliderDown()) return;
        int32_t automatic = 0;
        r.valid = api.GetRange(api.h,id,&r.range) == CAM_OK &&
                  api.Get(api.h,id,&r.raw,&automatic) == CAM_OK;
        const bool agc = id == CAM_GAIN && rows[CAM_EXPOSURE].mode->isChecked();
        int32_t position = 50;
        if (r.valid && !automatic && !agc)
            r.valid = api.ToSlider(api.h,id,r.raw,&position) == CAM_OK;
        if (r.mode) {
            r.mode->setChecked(r.valid && automatic);
            r.mode->setEnabled(r.valid && r.range.supports_auto);
        }
        r.slider->setEnabled(r.valid && !automatic && !agc &&
            (id != CAM_GAIN || rows[CAM_EXPOSURE].valid));
        if (r.valid) {
            const QSignalBlocker quiet(r.slider);
            r.slider->setValue(position);
        }
        const QString suffix = id == CAM_WB ? " K" : id == CAM_ROLL ? "°" : "";
        r.value->setText(r.valid ? QString::number(r.raw)+suffix : "—");
    }

    // 异常状态隐藏读数，电压电流需要 P4 外接采样硬件。
    void telemetry()
    {
        int32_t v = 0, state = 0;
        const QString temp = api.GetTemperature(api.h,&v,&state)==CAM_OK && state==1
            ? QString::number(v/10.0,'f',1)+" °C" : "—";
        const QString voltage = api.GetVoltage(api.h,&v,&state)==CAM_OK &&
            (state==2 || state==7 || state==8) ? QString::number(v)+" mV" : "—";
        const QString current = api.GetCurrent(api.h,&v,&state)==CAM_OK && state==2
            ? QString::number(v)+" mA" : "—";
        uint32_t flags = 0;
        QString saved = "状态未知";
        if (api.GetPersistence(api.h,&flags) == CAM_OK)
            saved = (flags&16) ? "保存异常" : (flags&8) ? "待保存" :
                    (flags&64) ? "有存档" : "未存档";
        metrics->setText(QString("P4 片温  %1      电压  %2      电流  %3      %4")
                         .arg(temp,voltage,current,saved));
    }

    // 每秒只轮询自动项和遥测。打开和手动写入后另做全量回读。
    void refresh(bool full)
    {
        if (refreshing) return;
        QScopedValueRollback<bool> guard(refreshing,true);
        readRow(CAM_EXPOSURE);
        readRow(CAM_GAIN);
        readRow(CAM_WB);
        telemetry();
        if (!full) return;
        for (int id = CAM_BRIGHTNESS; id <= CAM_ROLL; ++id)
            if (id != CAM_EXPOSURE && id != CAM_WB && id != CAM_GAIN) readRow(id);
        color->setEnabled(rows[CAM_SATURATION].valid);
        color->setChecked(rows[CAM_SATURATION].valid && rows[CAM_SATURATION].raw > 0);
        int32_t val = 0, automatic = 0;
        const bool validHz = api.Get(api.h,CAM_FREQUENCY,&val,&automatic)==CAM_OK;
        frequency->setEnabled(validHz);
        frequency->setCurrentIndex(validHz ? val : -1);
        const bool validLow = api.Get(api.h,CAM_LOW_LIGHT,&val,&automatic)==CAM_OK;
        low->setChecked(validLow && val);
        low->setEnabled(validLow);
        int32_t rgbRead[3]{};
        const bool validRgb = api.GetRGB(api.h,rgbRead,rgbRead+1,rgbRead+2) == CAM_OK;
        applyRgb->setEnabled(validRgb && rows[CAM_WB].valid && !rows[CAM_WB].mode->isChecked());
        for (int i = 0; i < 3; ++i) {
            rgb[i]->setEnabled(applyRgb->isEnabled());
            if (validRgb) rgb[i]->setValue(rgbRead[i]);
            else rgb[i]->clear();
        }
    }

public:
    explicit Panel(Api &client, bool demo) : api(client)
    {
        setWindowTitle("SC2336  ·  Qt 控制示例");
        resize(620,600);
        setStyleSheet("QWidget{font-size:14px;} QPushButton{padding:6px 12px;}"
                      "QComboBox,QSpinBox{padding:3px 5px;} QTabBar::tab{padding:8px 15px;}");
        auto *layout = new QVBoxLayout(this);
        layout->setSpacing(12);
        layout->setContentsMargins(20,18,20,18);
        auto *header = new QLabel(demo ? "离线模拟    数据由 SDK 生成，未连接相机" :
                                       "真实设备    修改参数会写入 P4");
        header->setStyleSheet(demo ? "padding:10px;color:#7b4600;background:#fff1d2;" :
                                    "padding:10px;color:#075047;background:#d9f4ed;");
        layout->addWidget(header);
        auto *tabs = new QTabWidget;
        layout->addWidget(tabs);
        auto *image = new QWidget;
        auto *camera = new QWidget;
        tabs->addTab(image,"图像");
        tabs->addTab(camera,"照相机");
        auto *a = new QGridLayout(image);
        auto *b = new QGridLayout(camera);
        for (auto *grid : {a,b}) {
            grid->setColumnStretch(1,1);
            grid->setVerticalSpacing(12);
            grid->setContentsMargins(16,16,16,16);
        }
        addRow(a,CAM_BRIGHTNESS,"亮度");
        addRow(a,CAM_CONTRAST,"对比度");
        addRow(a,CAM_HUE,"色调");
        addRow(a,CAM_SATURATION,"饱和度");
        addRow(a,CAM_SHARPNESS,"清晰度");
        addRow(a,CAM_GAMMA,"伽马");
        addRow(a,CAM_WB,"白平衡");
        addRow(a,CAM_BACKLIGHT,"逆光补偿");
        addRow(a,CAM_GAIN,"增益");
        const int extra = a->rowCount();
        frequency->addItems({"不防闪烁","50 Hz","60 Hz"});
        a->addWidget(new QLabel("电力线频率"),extra,0);
        a->addWidget(frequency,extra,1);
        a->addWidget(color,extra,2,1,2);
        connect(frequency,QOverload<int>::of(&QComboBox::activated),this,
                [this](int idx){ finish(api.Set(api.h,CAM_FREQUENCY,idx)); });
        connect(color,&QCheckBox::clicked,this,
                [this](bool on){ finish(api.SetColorEnabled(api.h,on)); });
        addRow(b,CAM_EXPOSURE,"曝光 (log₂ 秒)");
        addRow(b,CAM_ZOOM,"缩放");
        addRow(b,CAM_PAN,"水平平移");
        addRow(b,CAM_TILT,"垂直倾斜");
        addRow(b,CAM_ROLL,"画面旋转");
        auto *channels = new QHBoxLayout;
        for (int i=0; i<3; ++i) {
            rgb[i] = new QSpinBox;
            rgb[i]->setRange(0,100);
            rgb[i]->setPrefix(QString("RGB").mid(i,1)+"  ");
            channels->addWidget(rgb[i]);
        }
        channels->addWidget(applyRgb);
        connect(applyRgb,&QPushButton::clicked,this,[this]{
            finish(api.SetRGB(api.h,rgb[0]->value(),rgb[1]->value(),rgb[2]->value()));
        });
        b->addWidget(new QLabel("手动白平衡"),b->rowCount(),0);
        b->addLayout(channels,b->rowCount()-1,1,1,3);
        b->addWidget(low,b->rowCount(),0,1,4);
        connect(low,&QCheckBox::clicked,this,[this](bool on){ finish(api.Set(api.h,CAM_LOW_LIGHT,on)); });
        b->setRowStretch(b->rowCount(),1);
        layout->addWidget(metrics);
        auto *buttons = new QHBoxLayout;
        buttons->addWidget(status,1);
        auto *refreshButton = new QPushButton("重新读取");
        auto *resetButton = new QPushButton("本页手动项复位");
        buttons->addWidget(refreshButton);
        buttons->addWidget(resetButton);
        layout->addLayout(buttons);
        connect(refreshButton,&QPushButton::clicked,this,[this]{refresh(true);});
        connect(resetButton,&QPushButton::clicked,this,[this,tabs]{ finish(api.ResetPage(api.h,tabs->currentIndex())); });
        connect(&poll,&QTimer::timeout,this,[this]{ ++ticks; refresh(false); });
        refresh(true);
        poll.setTimerType(Qt::PreciseTimer);
        poll.start(1000);
    }


    // 自测必须通过模拟会话和真实的 Qt 信号槽，不打开摄像头。
    bool selfTest()
    {
#define CHECK(condition) do { if (!(condition)) { \
    qCritical() << "FAIL" << #condition << "line" << __LINE__ << "rc" << result; \
    return false; } } while (0)
        CHECK(api.IsDemo(api.h)==1 && ticks>0);
        for (int i=0; i<=CAM_ROLL; ++i) CHECK(rows[i].valid);
        CHECK(frequency->isEnabled() && low->isEnabled());
        frequency->activated(2);
        CHECK(result==CAM_OK && frequency->currentIndex()==2);
        rows[CAM_PAN].slider->setValue(100);
        CHECK(result==CAM_OK && rows[CAM_PAN].raw==10 && rows[CAM_ZOOM].raw==125);
        rows[CAM_ROLL].slider->setValue(0);
        CHECK(result==CAM_OK && rows[CAM_ROLL].raw==-180);
        finish(api.ResetPage(api.h,1));
        CHECK(result==CAM_OK && rows[CAM_ROLL].raw==0 && rows[CAM_ZOOM].raw==100);
        CHECK(metrics->text().contains("36.7") && metrics->text().contains("5010"));
        Row &ae=rows[CAM_EXPOSURE], &wb=rows[CAM_WB], &gain=rows[CAM_GAIN];
        CHECK(ae.mode->isChecked() && !gain.slider->isEnabled());
        ae.mode->click();
        CHECK(result==CAM_OK && !ae.mode->isChecked() && gain.slider->isEnabled());
        gain.slider->setValue(100);
        CHECK(result==CAM_OK && gain.raw==gain.range.max_value);
        ae.mode->click();
        CHECK(result==CAM_OK && ae.mode->isChecked() && !gain.slider->isEnabled());
        CHECK(applyRgb->isEnabled());
        rgb[0]->setValue(56);
        applyRgb->click();
        CHECK(result==CAM_OK && rgb[0]->value()==56);
        wb.mode->click();
        CHECK(result==CAM_OK && wb.mode->isChecked() && !wb.slider->isEnabled() && !applyRgb->isEnabled());
        CHECK(api.Set(api.h,CAM_WB,6100)==CAM_OK && api.SetAuto(api.h,CAM_WB,1)==CAM_OK);
        refresh(false);
        CHECK(wb.mode->isChecked() && wb.value->text()=="6100 K" && wb.slider->value()==50);
        rows[CAM_BRIGHTNESS].slider->setValue(75);
        CHECK(result==CAM_OK && rows[CAM_BRIGHTNESS].raw>rows[CAM_BRIGHTNESS].range.default_value);
        CHECK(api.Set(api.h,CAM_SATURATION,137)==CAM_OK);
        refresh(true);
        color->click();
        CHECK(result==CAM_OK && !color->isChecked() && rows[CAM_SATURATION].raw==0);
        int32_t saved=0;
        CHECK(api.GetLastSaturation(api.h,&saved)==CAM_OK && saved==137);
        color->click();
        CHECK(result==CAM_OK && color->isChecked() && rows[CAM_SATURATION].raw==137);
        low->click();
        CHECK(result==CAM_OK && low->isChecked());
        finish(api.ResetPage(api.h,0));
        CHECK(result==CAM_OK && wb.mode->isChecked() && ae.mode->isChecked());
        CHECK(rows[CAM_BRIGHTNESS].raw==rows[CAM_BRIGHTNESS].range.default_value);
#undef CHECK
        return true;
    }
};
} // namespace

// 无参数时打开模拟面板。只有 --device 分支会枚举或访问真机。
int main(int argc,char **argv)
{
    if (argc==2 && std::strcmp(argv[1],"--self-test")==0) {
        qputenv("QT_QPA_PLATFORM","offscreen");
        qputenv("QT_FORCE_STDERR_LOGGING","1");
        if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
            qputenv("QT_QPA_FONTDIR",qgetenv("SystemRoot")+"/Fonts");
    }
    QApplication app(argc,argv);
    const QStringList args=app.arguments().mid(1);
    const bool test=args==QStringList{"--self-test"};
    const bool real=(args.size()==1 || (args.size()==2 && !args.at(1).isEmpty() &&
                     !args.at(1).startsWith('-'))) && args.first()=="--device";
    if (!real && !test && !args.isEmpty() && args!=QStringList{"--demo"}) {
        qCritical() << "Usage: Sc2336Qt [--demo | --self-test | --device [DevicePath]]";
        return 1;
    }
    Api api;
    if (!api.load()) return 2;
    const QByteArray path=args.value(1).toUtf8();
    const int rc=real ? api.Open(args.size()==2 ? path.constData() : nullptr,&api.h)
                      : api.OpenDemo(&api.h);
    if (rc!=CAM_OK || !api.h || api.IsDemo(api.h)!=int(!real)) {
        qCritical() << "Cannot open requested session" << rc << api.ErrorText(rc);
        return 3;
    }
    int exitCode;
    {
        Panel panel(api,!real);
        if (test)
            QTimer::singleShot(1400,&panel,[&]{ app.exit(panel.selfTest() ? 0 : 4); });
        else panel.show();
        exitCode=app.exec();
    }
    if (api.close()!=CAM_OK) return 5;
    if (test && !exitCode)
        qInfo() << "PASS: Qt" << qVersion() << sizeof(void*)*8
                << "bit | DLL | demo | timer | AE/AWB | RGB | color | gain | PTZ | frequency | reset | telemetry | close";
    return exitCode;
}
