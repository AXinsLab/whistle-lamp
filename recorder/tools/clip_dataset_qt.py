"""
clip_dataset_qt.py — 长录音→训练样本切片 GUI 工具（PySide6 + pyqtgraph 高性能版）

设计：用 pyqtgraph 做大信号实时交互——波形自动降采样+裁剪到视口，语谱图只算一次，
导航/选段是 O(1)，10 分钟以上长录音(千万采样点)也能流畅平移缩放。

DSP/检测/反选/保存等纯逻辑全部放在 tools/clip_core.py。

相对旧版的功能增强（按用户需求）：
  3) 在波形上「点击候选段即选中」，再点「播放当前」即可试听（不用反复点下一个）。
  4) 自动保存全部时可「自动排除削顶段」（默认开）；削顶候选在波形上以灰红色常驻标记。
  5) 新增两种定长切片模式：定长网格（整段等分，适合环境音）/ 定长归一（检测后统一长度）。

用法：
    cd recorder
    uv run python tools/clip_dataset_qt.py [长录音.wav]

交互：
  - 滚轮缩放、左键拖拽平移（pyqtgraph 原生）；🏠 重置缩放看全貌。
  - 点击某个候选段 → 选中；拖动橙色选区两端 → 手动覆盖范围；红色虚线=实际保存边界(含留白)。
  - ←/→ 上/下候选，Enter 保存，空格 试听，Ctrl+Z 撤销。
"""
from __future__ import annotations
import sys
import tempfile
from pathlib import Path

import numpy as np
from scipy.signal import spectrogram

from PySide6 import QtCore, QtGui, QtWidgets
from PySide6.QtCore import Qt
import pyqtgraph as pg

# 让本脚本能 import 同目录的 clip_core 和上层的 src.dsp
sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import clip_core as core  # noqa: E402
from clip_core import Segment, COMMANDS, MERGE_PRESETS_MS  # noqa: E402
from src.dsp import DSPPipeline  # noqa: E402

# ── 切片模式 ────────────────────────────────────────────────────────────────
MODE_DETECT = "自动检测 (哨音/手势事件)"
MODE_INVERT = "反选背景 (取无信号间隙)"
MODE_GRID = "定长网格 (整段等分·环境音)"
MODE_NORM = "定长归一 (检测后统一长度)"
MODES = [MODE_DETECT, MODE_INVERT, MODE_GRID, MODE_NORM]

# 语谱图参数
SPEC_NPERSEG = 512
SPEC_NOVERLAP = 256
SPEC_FMAX = 5000.0
SPEC_DB_RANGE = 80.0   # 显示动态范围(dB)

# 候选段配色
COL_CAND = (165, 214, 167, 70)     # 普通候选：浅绿
COL_CUR = (255, 213, 79, 110)      # 当前候选：琥珀
COL_CLIP = (180, 120, 120, 90)     # 削顶候选：灰红常驻警告

pg.setConfigOptions(antialias=True, imageAxisOrder="row-major",
                    background="#fafafa", foreground="#222")


class _ExtractWorker(QtCore.QThread):
    """后台跑 DSP 特征提取（10 分钟文件约十几秒），完成后发回逐帧数组。
    放后台是为了避免开大文件时主窗口"未响应"；提取期间波形/语谱图已可浏览。
    """
    done = QtCore.Signal(object)

    def __init__(self, pcm, pipe):
        super().__init__()
        self._pcm = pcm
        self._pipe = pipe

    def run(self):
        self.done.emit(core.extract_frame_arrays(self._pcm, self._pipe))


class ClipperQtApp(QtWidgets.QMainWindow):
    def __init__(self, init_wav: Path | None = None):
        super().__init__()
        self.setWindowTitle("口哨数据集切片工具 · Qt 高性能版 (P4 准备)")
        self.resize(1480, 940)

        self.repo = core._find_repo_root()
        self.pipe = DSPPipeline.from_config(self.repo / "config" / "dsp_params.json")

        # 状态
        self.sr = 16000
        self.pcm: np.ndarray | None = None
        self.wav_path: Path | None = None
        self.candidates: list[Segment] = []
        self.cand_clipped: list[bool] = []   # 每个候选(含留白)是否削顶
        self.cur_idx = -1
        self.cur_sel: Segment | None = None   # 手动拖拽覆盖的核心段
        self.saved_files: list[Path] = []
        self._feat_arrays: dict | None = None  # 缓存逐帧特征(调阈值免重跑FFT)
        self._suppress_region = False          # 程序化设置选区时屏蔽回调
        self._extracting = False               # 后台特征提取进行中
        self._worker: _ExtractWorker | None = None

        self._icons = self._make_arrow_icons()
        self._build_ui()
        self._apply_style()
        if init_wav:
            self._open_wav(init_wav)

    # ── 控件图标（QSS 不支持 CSS 三角形，必须给真实图片）──────────────────────
    def _make_arrow_icons(self) -> dict:
        """运行时用 QPainter 画下/上三角箭头与对勾的 PNG，返回 {名称: posix路径}。
        失败则返回 {}，_apply_style 会退回 Fusion 原生箭头。
        """
        try:
            d = Path(tempfile.gettempdir()) / "clip_qt_icons"
            d.mkdir(parents=True, exist_ok=True)
            S = 16
            normal, accent = "#607d8b", "#1e88e5"
            down_pts = [(3.5, 6.0), (12.5, 6.0), (8.0, 11.0)]
            up_pts = [(3.5, 10.0), (12.5, 10.0), (8.0, 5.0)]

            def _triangle(path: Path, pts, color):
                pm = QtGui.QPixmap(S, S); pm.fill(Qt.transparent)
                p = QtGui.QPainter(pm); p.setRenderHint(QtGui.QPainter.Antialiasing, True)
                p.setPen(Qt.NoPen); p.setBrush(QtGui.QColor(color))
                p.drawPolygon(QtGui.QPolygonF([QtCore.QPointF(x, y) for x, y in pts]))
                p.end(); pm.save(str(path))

            def _check(path: Path, color):
                pm = QtGui.QPixmap(S, S); pm.fill(Qt.transparent)
                p = QtGui.QPainter(pm); p.setRenderHint(QtGui.QPainter.Antialiasing, True)
                pen = QtGui.QPen(QtGui.QColor(color)); pen.setWidth(2)
                pen.setCapStyle(Qt.RoundCap); pen.setJoinStyle(Qt.RoundJoin)
                p.setPen(pen)
                path_ = QtGui.QPainterPath()
                path_.moveTo(3.5, 8.5); path_.lineTo(6.8, 12.0); path_.lineTo(12.5, 4.5)
                p.drawPath(path_); p.end(); pm.save(str(path))

            ic = {"down": d / "down.png", "down_on": d / "down_on.png",
                  "up": d / "up.png", "up_on": d / "up_on.png", "check": d / "check.png"}
            _triangle(ic["down"], down_pts, normal)
            _triangle(ic["down_on"], down_pts, accent)
            _triangle(ic["up"], up_pts, normal)
            _triangle(ic["up_on"], up_pts, accent)
            _check(ic["check"], "#ffffff")
            return {k: v.as_posix() for k, v in ic.items()}
        except Exception:
            return {}

    # ── UI 构建 ────────────────────────────────────────────────────────────
    def _build_ui(self):
        central = QtWidgets.QWidget()
        self.setCentralWidget(central)
        root = QtWidgets.QHBoxLayout(central)
        root.setContentsMargins(8, 8, 8, 8)
        root.setSpacing(8)

        # 左侧控制栏（可滚动）
        sidebar = self._build_sidebar()
        scroll = QtWidgets.QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setWidget(sidebar)
        scroll.setFixedWidth(340)
        scroll.setFrameShape(QtWidgets.QFrame.NoFrame)
        root.addWidget(scroll)

        # 右侧：绘图 + 状态 + 按钮
        right = QtWidgets.QVBoxLayout()
        right.setSpacing(6)
        root.addLayout(right, 1)

        self._build_plots()
        right.addWidget(self.glw, 1)

        self.lvl_lbl = QtWidgets.QLabel("")
        self.lvl_lbl.setObjectName("levelLabel")
        right.addWidget(self.lvl_lbl)

        self.status_lbl = QtWidgets.QLabel("打开一个长录音开始")
        self.status_lbl.setObjectName("statusLabel")
        self.status_lbl.setWordWrap(True)
        self.status_lbl.setMinimumHeight(46)
        right.addWidget(self.status_lbl)

        right.addLayout(self._build_action_row())

    def _build_sidebar(self) -> QtWidgets.QWidget:
        w = QtWidgets.QWidget()
        v = QtWidgets.QVBoxLayout(w)
        v.setSpacing(10)
        v.setContentsMargins(2, 2, 8, 2)

        # 文件
        gb_file = self._group("文件")
        self.open_btn = QtWidgets.QPushButton("📂  打开长录音")
        self.open_btn.clicked.connect(self._on_open)
        gb_file.addWidget(self.open_btn)
        self.file_lbl = QtWidgets.QLabel("(未打开)")
        self.file_lbl.setWordWrap(True)
        self.file_lbl.setStyleSheet("color:#666;")
        gb_file.addWidget(self.file_lbl)
        v.addWidget(gb_file.box)

        # 命名
        gb_name = self._group("样本命名")
        self.cmd_cb = QtWidgets.QComboBox()
        self.cmd_cb.addItems(COMMANDS)
        self.cmd_cb.currentTextChanged.connect(self._on_cmd_change)
        gb_name.form("命令", self.cmd_cb)
        self.user_edit = QtWidgets.QLineEdit("user01")
        gb_name.form("用户", self.user_edit)
        self.seq_spin = QtWidgets.QSpinBox()
        self.seq_spin.setRange(1, 999)
        gb_name.form("起始序号", self.seq_spin)
        v.addWidget(gb_name.box)

        # 切片模式
        gb_mode = self._group("切片模式")
        self.mode_cb = QtWidgets.QComboBox()
        self.mode_cb.addItems(MODES)
        self.mode_cb.currentTextChanged.connect(lambda _=None: self._redetect())
        gb_mode.addWidget(self.mode_cb)
        self.chunk_spin = QtWidgets.QDoubleSpinBox()
        self.chunk_spin.setRange(0.5, 10.0); self.chunk_spin.setSingleStep(0.5)
        self.chunk_spin.setValue(2.0); self.chunk_spin.setDecimals(1)
        self.chunk_spin.valueChanged.connect(lambda _=None: self._redetect())
        gb_mode.form("定长/块长 (s)", self.chunk_spin)
        hint = QtWidgets.QLabel("反选/定长模式下生效")
        hint.setStyleSheet("color:#888; font-size:11px;")
        gb_mode.addWidget(hint)
        v.addWidget(gb_mode.box)

        # 检测参数
        gb_det = self._group("检测参数")
        self.vad_spin = QtWidgets.QDoubleSpinBox()
        self.vad_spin.setRange(0.10, 0.90); self.vad_spin.setSingleStep(0.05)
        self.vad_spin.setValue(0.50); self.vad_spin.setDecimals(2)
        self.vad_spin.valueChanged.connect(lambda _=None: self._redetect())
        gb_det.form("音量阈值 (↓更敏感)", self.vad_spin)
        self.conf_spin = QtWidgets.QDoubleSpinBox()
        self.conf_spin.setRange(5.0, 50.0); self.conf_spin.setSingleStep(1.0)
        self.conf_spin.setValue(15.0); self.conf_spin.setDecimals(1)
        self.conf_spin.valueChanged.connect(lambda _=None: self._redetect())
        gb_det.form("F0置信度 (↓更宽松)", self.conf_spin)
        self.merge_spin = QtWidgets.QSpinBox()
        self.merge_spin.setRange(50, 800); self.merge_spin.setSingleStep(50)
        self.merge_spin.setValue(MERGE_PRESETS_MS["on"])
        self.merge_spin.valueChanged.connect(lambda _=None: self._redetect())
        gb_det.form("段间合并 (ms)", self.merge_spin)
        self.redetect_btn = QtWidgets.QPushButton("↻  重新检测")
        self.redetect_btn.clicked.connect(self._redetect)
        gb_det.addWidget(self.redetect_btn)
        v.addWidget(gb_det.box)

        # 留白
        gb_pad = self._group("前后留白")
        self.pre_spin = QtWidgets.QSpinBox()
        self.pre_spin.setRange(0, 1000); self.pre_spin.setSingleStep(50); self.pre_spin.setValue(200)
        self.pre_spin.valueChanged.connect(lambda _=None: self._on_padding_changed())
        gb_pad.form("前留白 (ms)", self.pre_spin)
        self.post_spin = QtWidgets.QSpinBox()
        self.post_spin.setRange(0, 1000); self.post_spin.setSingleStep(50); self.post_spin.setValue(200)
        self.post_spin.valueChanged.connect(lambda _=None: self._on_padding_changed())
        gb_pad.form("后留白 (ms)", self.post_spin)
        v.addWidget(gb_pad.box)

        # 输出
        gb_out = self._group("输出目录")
        self.outdir_edit = QtWidgets.QLineEdit(str(self.repo / "recorder" / "data" / "clips"))
        gb_out.addWidget(self.outdir_edit)
        pick = QtWidgets.QPushButton("📁  选择输出目录")
        pick.clicked.connect(self._pick_outdir)
        gb_out.addWidget(pick)
        v.addWidget(gb_out.box)

        # 批量
        gb_batch = self._group("批量保存")
        self.exclude_clip_chk = QtWidgets.QCheckBox("自动排除削顶段")
        self.exclude_clip_chk.setChecked(True)
        gb_batch.addWidget(self.exclude_clip_chk)
        self.autosave_btn = QtWidgets.QPushButton("🚀  自动保存全部候选")
        self.autosave_btn.clicked.connect(self._auto_save_all)
        gb_batch.addWidget(self.autosave_btn)
        v.addWidget(gb_batch.box)

        v.addStretch(1)
        return w

    def _build_plots(self):
        self.glw = pg.GraphicsLayoutWidget()
        # 波形
        self.p_wave = self.glw.addPlot(row=0, col=0)
        self.p_wave.setMouseEnabled(x=True, y=False)
        self.p_wave.setMenuEnabled(False)
        self.p_wave.showGrid(x=True, y=True, alpha=0.15)
        self.p_wave.setLabel("left", "幅度")
        self.p_wave.setYRange(-1.05, 1.05)
        self.p_wave.setTitle("波形")
        self.wave_curve = self.p_wave.plot([], [], pen=pg.mkPen("#3a3a3a", width=1))
        self.wave_curve.setDownsampling(auto=True, method="peak")
        self.wave_curve.setClipToView(True)

        # 语谱图
        self.p_spec = self.glw.addPlot(row=1, col=0)
        self.p_spec.setXLink(self.p_wave)
        self.p_spec.setMouseEnabled(x=True, y=False)
        self.p_spec.setMenuEnabled(False)
        self.p_spec.setLabel("left", "频率 (Hz)")
        self.p_spec.setLabel("bottom", "时间 (s)")
        self.p_spec.setYRange(0, SPEC_FMAX)
        self.spec_img = pg.ImageItem()
        self.p_spec.addItem(self.spec_img)
        try:
            cmap = pg.colormap.get("magma", source="matplotlib")
        except Exception:
            cmap = pg.colormap.get("CET-L9")
        self.spec_img.setColorMap(cmap)

        self.glw.ci.layout.setRowStretchFactor(0, 1)
        self.glw.ci.layout.setRowStretchFactor(1, 1)

        # 当前候选区域所用的容器
        self.cand_regions: list[pg.LinearRegionItem] = []

        # 可拖拽的核心选区（橙色），手动覆盖范围用
        self.sel_region = pg.LinearRegionItem(
            values=[0, 0], movable=True,
            brush=pg.mkBrush(255, 143, 0, 50),
            pen=pg.mkPen("#ff8f00", width=2),
            hoverBrush=pg.mkBrush(255, 143, 0, 80))
        self.sel_region.setZValue(20)
        self.p_wave.addItem(self.sel_region)
        self.sel_region.sigRegionChanged.connect(self._on_sel_region_changing)
        self.sel_region.sigRegionChangeFinished.connect(self._on_sel_region_finished)

        # 实际保存边界（含留白）红色虚线，两张图各两条
        pen = pg.mkPen("#e53935", width=1, style=Qt.DashLine)
        self.eff_lines = {
            "wave": [pg.InfiniteLine(angle=90, movable=False, pen=pen) for _ in range(2)],
            "spec": [pg.InfiniteLine(angle=90, movable=False, pen=pen) for _ in range(2)],
        }
        for ln in self.eff_lines["wave"]:
            ln.setZValue(15); self.p_wave.addItem(ln)
        for ln in self.eff_lines["spec"]:
            ln.setZValue(15); self.p_spec.addItem(ln)

        # 点击波形选中候选
        self.p_wave.scene().sigMouseClicked.connect(self._on_plot_clicked)

    def _build_action_row(self) -> QtWidgets.QHBoxLayout:
        row = QtWidgets.QHBoxLayout()
        row.setSpacing(6)

        def mkbtn(text, slot, primary=False):
            b = QtWidgets.QPushButton(text)
            b.clicked.connect(slot)
            if primary:
                b.setObjectName("primaryBtn")
            row.addWidget(b)
            return b

        mkbtn("◀ 上一个", self._prev)
        mkbtn("下一个 ▶", self._next)
        mkbtn("▶ 播放当前", self._play)
        mkbtn("💾 保存当前 (Enter)", self._save, primary=True)
        mkbtn("跳过", self._next)
        mkbtn("↺ 撤销", self._undo)
        sep = QtWidgets.QFrame(); sep.setFrameShape(QtWidgets.QFrame.VLine)
        row.addWidget(sep)
        mkbtn("🏠 重置缩放", self._reset_zoom)
        row.addStretch(1)
        self.saved_lbl = QtWidgets.QLabel("已保存: 0")
        self.saved_lbl.setStyleSheet("color:#2e7d32; font-weight:bold;")
        row.addWidget(self.saved_lbl)

        # 快捷键
        for key, slot in [(Qt.Key_Left, self._prev), (Qt.Key_Right, self._next),
                          (Qt.Key_Return, self._save), (Qt.Key_Enter, self._save),
                          (Qt.Key_Space, self._play)]:
            sc = QtGui.QShortcut(QtGui.QKeySequence(key), self)
            sc.setContext(Qt.ApplicationShortcut)
            sc.activated.connect(slot)
        sc = QtGui.QShortcut(QtGui.QKeySequence("Ctrl+Z"), self)
        sc.setContext(Qt.ApplicationShortcut)
        sc.activated.connect(self._undo)
        return row

    # 小工具：带表单能力的 GroupBox 包装
    class _Group:
        def __init__(self, title):
            self.box = QtWidgets.QGroupBox(title)
            self._v = QtWidgets.QVBoxLayout(self.box)
            self._v.setSpacing(6)

        def addWidget(self, w):
            self._v.addWidget(w)

        def form(self, label, widget):
            row = QtWidgets.QHBoxLayout()
            lbl = QtWidgets.QLabel(label)
            lbl.setMinimumWidth(120)
            row.addWidget(lbl)
            row.addWidget(widget, 1)
            self._v.addLayout(row)

    def _group(self, title):
        return ClipperQtApp._Group(title)

    def _apply_style(self):
        base = """
            QMainWindow, QWidget { background:#f4f5f7; color:#222; font-size:13px; }
            QGroupBox { background:#ffffff; border:1px solid #e0e0e0; border-radius:8px;
                        margin-top:10px; padding:8px; font-weight:bold; }
            QGroupBox::title { subcontrol-origin:margin; left:10px; padding:0 4px; color:#37474f; }
            QPushButton { background:#ffffff; border:1px solid #cfd8dc; border-radius:6px;
                          padding:6px 10px; }
            QPushButton:hover { background:#eceff1; }
            QPushButton:pressed { background:#cfd8dc; }
            QPushButton#primaryBtn { background:#1e88e5; color:white; border:none; font-weight:bold; }
            QPushButton#primaryBtn:hover { background:#1976d2; }

            QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox {
                background:#ffffff; border:1px solid #cfd8dc; border-radius:6px;
                padding:4px 8px; min-height:20px; }
            QLineEdit:hover, QComboBox:hover, QSpinBox:hover, QDoubleSpinBox:hover {
                border-color:#90a4ae; }
            QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus {
                border-color:#1e88e5; }

            /* 下拉弹出列表（与图标无关，恒定生效） */
            QComboBox QAbstractItemView {
                background:#ffffff; border:1px solid #cfd8dc; border-radius:6px; padding:4px;
                outline:none; selection-background-color:#1e88e5; selection-color:#ffffff; }
            QComboBox QAbstractItemView::item { min-height:24px; padding:2px 6px; border-radius:4px; }

            QCheckBox { spacing:6px; }
            QCheckBox::indicator { width:16px; height:16px; border:1px solid #cfd8dc;
                                   border-radius:4px; background:#ffffff; }
            QCheckBox::indicator:hover { border-color:#1e88e5; }
            QCheckBox::indicator:checked { background:#1e88e5; border-color:#1e88e5; }

            QLabel#levelLabel { color:#0277bd; font-family:Consolas,monospace; font-size:12px; }
            QLabel#statusLabel { background:#ffffff; border:1px solid #e0e0e0; border-radius:6px;
                                 padding:6px 8px; font-family:Consolas,monospace; }
            QScrollArea { background:transparent; }
        """

        ic = self._icons or {}
        if ic:
            # 用真实 PNG 箭头/对勾自定义下拉与微调（Qt QSS 唯一可靠方式）
            arrows = f"""
            QComboBox::drop-down {{
                subcontrol-origin:padding; subcontrol-position:center right;
                width:26px; border:none; border-left:1px solid #eceff1; }}
            QComboBox::down-arrow {{ image:url({ic['down']}); width:14px; height:14px; }}
            QComboBox::down-arrow:on, QComboBox::down-arrow:hover {{ image:url({ic['down_on']}); }}

            QSpinBox, QDoubleSpinBox {{ padding-right:24px; }}
            QSpinBox::up-button, QDoubleSpinBox::up-button {{
                subcontrol-origin:border; subcontrol-position:top right; width:22px;
                border:none; border-left:1px solid #eceff1; border-top-right-radius:6px;
                background:#f4f7f9; }}
            QSpinBox::down-button, QDoubleSpinBox::down-button {{
                subcontrol-origin:border; subcontrol-position:bottom right; width:22px;
                border:none; border-left:1px solid #eceff1; border-bottom-right-radius:6px;
                background:#f4f7f9; }}
            QSpinBox::up-button:hover, QDoubleSpinBox::up-button:hover,
            QSpinBox::down-button:hover, QDoubleSpinBox::down-button:hover {{ background:#e3f2fd; }}
            QSpinBox::up-button:pressed, QDoubleSpinBox::up-button:pressed,
            QSpinBox::down-button:pressed, QDoubleSpinBox::down-button:pressed {{ background:#bbdefb; }}
            QSpinBox::up-arrow, QDoubleSpinBox::up-arrow {{ image:url({ic['up']}); width:12px; height:12px; }}
            QSpinBox::down-arrow, QDoubleSpinBox::down-arrow {{ image:url({ic['down']}); width:12px; height:12px; }}
            QSpinBox::up-arrow:hover, QDoubleSpinBox::up-arrow:hover {{ image:url({ic['up_on']}); }}
            QSpinBox::down-arrow:hover, QDoubleSpinBox::down-arrow:hover {{ image:url({ic['down_on']}); }}

            QCheckBox::indicator:checked {{ image:url({ic['check']}); }}
            """
        else:
            arrows = ""  # 退回 Fusion 原生箭头
        self.setStyleSheet(base + arrows)

    # ── 打开 / 检测 ─────────────────────────────────────────────────────────
    def _on_open(self):
        path, _ = QtWidgets.QFileDialog.getOpenFileName(
            self, "打开长录音", str(self.repo / "recorder" / "data"), "WAV (*.wav)")
        if path:
            self._open_wav(Path(path))

    def _pick_outdir(self):
        d = QtWidgets.QFileDialog.getExistingDirectory(self, "选择输出目录", self.outdir_edit.text())
        if d:
            self.outdir_edit.setText(d)

    def _on_cmd_change(self, cmd: str):
        """切命令时套用段间合并预设（会触发 merge 的 valueChanged → 重检测）。"""
        if cmd in MERGE_PRESETS_MS:
            self.merge_spin.setValue(MERGE_PRESETS_MS[cmd])

    def _open_wav(self, path: Path):
        try:
            self.sr, self.pcm = core.load_wav(path)
        except Exception as e:
            QtWidgets.QMessageBox.critical(self, "打开失败", str(e)); return
        self.wav_path = path
        self.file_lbl.setText(f"{path.name}\n{len(self.pcm)/self.sr:.1f}s")
        self._feat_arrays = None  # 新文件，特征缓存失效

        # 波形画一次
        t = np.arange(len(self.pcm), dtype=np.float64) / self.sr
        self.wave_curve.setData(t, self.pcm.astype(np.float64) / 32768.0)
        # 语谱图算一次
        self._draw_spectrogram()
        self._reset_zoom()
        # 清掉旧候选，后台提取特征（大文件十几秒，期间可浏览波形）
        self.candidates = []
        self._rebuild_candidate_regions()
        self.cur_idx = -1
        self.cur_sel = None
        self.sel_region.setVisible(False)
        self._update_effective_lines()
        self._start_extraction()

    def _start_extraction(self):
        self._extracting = True
        self.status_lbl.setText("提取特征中…（可先用滚轮缩放、拖拽浏览波形/语谱图）")
        QtWidgets.QApplication.processEvents()
        self._worker = _ExtractWorker(self.pcm, self.pipe)
        self._worker.done.connect(self._on_features_ready)
        self._worker.start()

    def _on_features_ready(self, arrays: dict):
        self._feat_arrays = arrays
        self._extracting = False
        self._redetect()

    def _draw_spectrogram(self):
        x = self.pcm.astype(np.float32) / 32768.0
        f, t, Sxx = spectrogram(x, fs=self.sr, nperseg=SPEC_NPERSEG,
                                noverlap=SPEC_NOVERLAP, mode="magnitude")
        fmask = f <= SPEC_FMAX
        f = f[fmask]; Sxx = Sxx[fmask]
        Sxx_db = 20.0 * np.log10(Sxx + 1e-6)
        vmax = float(Sxx_db.max())
        vmin = vmax - SPEC_DB_RANGE
        # row-major: 第一轴=freq(y)，第二轴=time(x)
        self.spec_img.setImage(Sxx_db, autoLevels=False, levels=(vmin, vmax))
        total_t = len(self.pcm) / self.sr
        fmax = float(f[-1]) if len(f) else SPEC_FMAX
        self.spec_img.setRect(QtCore.QRectF(0.0, 0.0, total_t, fmax))
        self.p_spec.setYRange(0, fmax)

    def _redetect(self):
        # 特征还没提取好（后台进行中或没开文件）就先不切，等 _on_features_ready 再切
        if self.pcm is None or self._feat_arrays is None:
            return
        vad_on = float(self.vad_spin.value())
        f0_min = float(self.conf_spin.value())
        sig = core.segments_from_features(
            self._feat_arrays, len(self.pcm), self.sr, self.pipe,
            merge_gap_ms=int(self.merge_spin.value()),
            vad_on=vad_on, f0_conf_min=f0_min)
        chunk = float(self.chunk_spin.value())
        mode = self.mode_cb.currentText()
        if mode == MODE_INVERT:
            self.candidates = core.invert_segments(sig, len(self.pcm), self.sr, chunk_dur_s=chunk)
        elif mode == MODE_GRID:
            self.candidates = core.grid_tile_segments(len(self.pcm), self.sr, chunk_dur_s=chunk)
        elif mode == MODE_NORM:
            self.candidates = core.normalize_to_fixed(sig, len(self.pcm), self.sr, fixed_dur_s=chunk)
        else:
            self.candidates = sig

        self.cur_sel = None
        self.cur_idx = 0 if self.candidates else -1
        self._rebuild_candidate_regions()
        self._update_level_hint(vad_on)
        self._select_index(self.cur_idx, recenter=True)

    # ── 候选段绘制 ──────────────────────────────────────────────────────────
    def _rebuild_candidate_regions(self):
        for r in self.cand_regions:
            self.p_wave.removeItem(r)
        self.cand_regions.clear()
        # 预算每个候选(含留白)是否削顶
        self._recompute_clip_flags()
        for i, seg in enumerate(self.candidates):
            reg = pg.LinearRegionItem(
                values=[seg.start / self.sr, seg.end / self.sr],
                movable=False, brush=pg.mkBrush(*self._cand_color(i)),
                pen=pg.mkPen(0, 0, 0, 0))
            reg.setZValue(5)
            self.p_wave.addItem(reg)
            self.cand_regions.append(reg)

    def _recompute_clip_flags(self):
        self.cand_clipped = []
        for seg in self.candidates:
            eff = self._with_padding(seg)
            self.cand_clipped.append(core.is_clipped(self.pcm[eff.start:eff.end]))

    def _cand_color(self, i: int):
        if i == self.cur_idx:
            return COL_CUR
        if i < len(self.cand_clipped) and self.cand_clipped[i]:
            return COL_CLIP
        return COL_CAND

    def _recolor_candidates(self):
        for i, reg in enumerate(self.cand_regions):
            reg.setBrush(pg.mkBrush(*self._cand_color(i)))
            reg.update()

    # ── 选择 / 导航 ─────────────────────────────────────────────────────────
    def _select_index(self, idx: int, recenter: bool = False):
        self.cur_idx = idx
        self.cur_sel = None
        self._recolor_candidates()
        core_seg = self._core_segment()
        if core_seg is not None:
            self._suppress_region = True
            self.sel_region.setRegion([core_seg.start / self.sr, core_seg.end / self.sr])
            self._suppress_region = False
            self.sel_region.setVisible(True)
            if recenter:
                self._reset_zoom()
            else:
                self._scroll_into_view()
        else:
            self.sel_region.setVisible(False)
        self._update_effective_lines()
        self._update_status()

    def _prev(self):
        if not self.candidates:
            return
        self._select_index(max(0, self.cur_idx - 1))

    def _next(self):
        if not self.candidates:
            return
        self._select_index(min(len(self.candidates) - 1, self.cur_idx + 1))

    def _on_plot_clicked(self, ev):
        """左键单击波形：选中点击处所在的候选段。"""
        if self.pcm is None or ev.button() != Qt.LeftButton:
            return
        vb = self.p_wave.getViewBox()
        x = vb.mapSceneToView(ev.scenePos()).x()
        sample = int(x * self.sr)
        for i, seg in enumerate(self.candidates):
            if seg.start <= sample <= seg.end:
                if i != self.cur_idx:
                    self._select_index(i)
                return

    def _scroll_into_view(self):
        seg = self._effective_segment()
        if seg is None:
            return
        x0, x1 = self.p_wave.getViewBox().viewRange()[0]
        width = x1 - x0
        mid = (seg.start + seg.end) / 2 / self.sr
        if x0 <= mid <= x1:
            return
        total = len(self.pcm) / self.sr
        lo = max(0.0, mid - width / 2)
        hi = min(total, lo + width)
        lo = max(0.0, hi - width)
        self.p_wave.setXRange(lo, hi, padding=0)

    def _reset_zoom(self):
        if self.pcm is None:
            return
        self.p_wave.setXRange(0, len(self.pcm) / self.sr, padding=0)

    # ── 手动选区回调 ────────────────────────────────────────────────────────
    def _on_sel_region_changing(self, _region):
        if self._suppress_region:
            return
        self._update_effective_lines()

    def _on_sel_region_finished(self, _region):
        if self._suppress_region or self.pcm is None:
            return
        lo, hi = self.sel_region.getRegion()
        s = max(0, int(lo * self.sr))
        e = min(len(self.pcm), int(hi * self.sr))
        if e - s < int(0.1 * self.sr):
            return
        self.cur_sel = Segment(start=s, end=e)
        self._update_effective_lines()
        self._update_status(custom=True)

    def _on_padding_changed(self):
        if self.pcm is None:
            return
        self._recompute_clip_flags()
        self._recolor_candidates()
        self._update_effective_lines()
        self._update_status(custom=self.cur_sel is not None)

    # ── 选段计算 ────────────────────────────────────────────────────────────
    def _core_segment(self) -> Segment | None:
        if self.cur_sel is not None:
            return self.cur_sel
        if 0 <= self.cur_idx < len(self.candidates):
            return self.candidates[self.cur_idx]
        return None

    def _with_padding(self, core_seg: Segment) -> Segment:
        pre = int(self.pre_spin.value() / 1000 * self.sr)
        post = int(self.post_spin.value() / 1000 * self.sr)
        return Segment(start=max(0, core_seg.start - pre),
                       end=min(len(self.pcm), core_seg.end + post))

    def _effective_segment(self) -> Segment | None:
        core_seg = self._core_segment()
        if core_seg is None:
            return None
        return self._with_padding(core_seg)

    def _update_effective_lines(self):
        eff = self._effective_segment()
        vis = eff is not None
        for grp in ("wave", "spec"):
            self.eff_lines[grp][0].setVisible(vis)
            self.eff_lines[grp][1].setVisible(vis)
        if eff is not None:
            for grp in ("wave", "spec"):
                self.eff_lines[grp][0].setValue(eff.start / self.sr)
                self.eff_lines[grp][1].setValue(eff.end / self.sr)

    # ── 状态与音量提示 ──────────────────────────────────────────────────────
    def _update_level_hint(self, vad_on: float):
        if self.pcm is None:
            self.lvl_lbl.setText(""); return
        x = self.pcm.astype(np.float32) / 32768.0
        rms = float(np.sqrt(np.mean(x ** 2)))
        peak = float(np.max(np.abs(x)))
        rms_db = 20 * np.log10(rms + 1e-12)
        peak_db = 20 * np.log10(peak + 1e-12)
        nf, rng = self.pipe.vad_noise_floor, self.pipe.vad_range
        thr_db = nf + vad_on * rng
        n_clip = sum(self.cand_clipped)
        self.lvl_lbl.setText(
            f"录音 峰值{peak_db:+.1f}dBFS RMS{rms_db:+.1f}dBFS  ·  "
            f"当前音量阈值≈{thr_db:.0f}dBFS  ·  候选 {len(self.candidates)} 段"
            f"（削顶 {n_clip}）")

    def _update_status(self, custom: bool = False):
        eff = self._effective_segment()
        if eff is None:
            self.status_lbl.setText("无候选/选区  ·  ←/→ 浏览，点击波形候选选中，或拖橙色选区手动选")
            return
        clip = self.pcm[eff.start:eff.end]
        peak = float(np.max(np.abs(clip))) / 32768.0
        rms_db = 20 * np.log10(np.sqrt(np.mean((clip / 32768.0) ** 2)) + 1e-9)
        peak_db = 20 * np.log10(peak + 1e-9)
        clipped = peak >= 0.999
        feats = self.pipe.process_pcm(clip)
        active = [f for f in feats if f.vad_active]
        if active:
            f0s = [f.f0_hz for f in active]
            confs = [f.f0_conf for f in active]
            flats = [f.spectral_flatness for f in active]
            f0_text = (f"F0 {min(f0s):.0f}~{max(f0s):.0f}Hz · 置信度中位 "
                       f"{np.median(confs):.1f} · 平坦度中位 {np.median(flats):.3f}")
        else:
            f0_text = "(此段无 VAD 活跃帧)"; confs = []

        flags = []
        if clipped: flags.append("⚠削顶")
        if peak_db < -25: flags.append("⚠太轻")
        if active and np.median(confs) < 20: flags.append("⚠置信度低 像噪声")
        flags_str = " ".join(flags) if flags else "✓"

        src = "手动选" if custom else (f"候选 {self.cur_idx + 1}/{len(self.candidates)}")
        self.status_lbl.setText(
            f"{src}  ·  {eff.start/self.sr:.2f}s~{eff.end/self.sr:.2f}s  "
            f"({(eff.end-eff.start)/self.sr:.2f}s)\n"
            f"峰值 {peak_db:+.1f}dBFS  RMS {rms_db:+.1f}dBFS  ·  {f0_text}  ·  {flags_str}")

    # ── 播放 / 保存 / 撤销 ──────────────────────────────────────────────────
    def _play(self):
        eff = self._effective_segment()
        if eff is None:
            return
        clip = self.pcm[eff.start:eff.end]
        tmp = Path(tempfile.gettempdir()) / "_clip_preview.wav"
        core.save_wav(tmp, clip, self.sr)
        try:
            import winsound
            winsound.PlaySound(str(tmp), winsound.SND_FILENAME | winsound.SND_ASYNC)
        except Exception:
            QtWidgets.QMessageBox.information(self, "播放", f"已写入预览: {tmp}（请用系统播放器打开）")

    def _next_free_path(self, outdir: Path, cmd: str, user: str, seq: int) -> tuple[Path, int]:
        while True:
            p = outdir / f"{cmd}_{user}_{seq:03d}.wav"
            if not p.exists():
                return p, seq
            seq += 1

    def _save(self):
        eff = self._effective_segment()
        if eff is None:
            QtWidgets.QMessageBox.warning(self, "无选区", "先点击/拖拽选择或选一个候选"); return
        clip = self.pcm[eff.start:eff.end]
        if core.is_clipped(clip, thr=int(0.999 * 32768)):
            if QtWidgets.QMessageBox.question(
                    self, "削顶警告", "此段削顶，仍要保存吗？(建议跳过/重录)"
                    ) != QtWidgets.QMessageBox.Yes:
                return
        outdir = Path(self.outdir_edit.text())
        outdir.mkdir(parents=True, exist_ok=True)
        p, seq = self._next_free_path(outdir, self.cmd_cb.currentText(),
                                      self.user_edit.text(), int(self.seq_spin.value()))
        core.save_wav(p, clip, self.sr)
        self.saved_files.append(p)
        self.seq_spin.setValue(seq + 1)
        self.saved_lbl.setText(f"已保存: {len(self.saved_files)}")
        if 0 <= self.cur_idx < len(self.candidates) - 1:
            self._select_index(self.cur_idx + 1)
        else:
            self.status_lbl.setText(f"✓ 保存 {p.name}  ·  已到最后候选")

    def _undo(self):
        if not self.saved_files:
            return
        last = self.saved_files.pop()
        try:
            last.unlink()
            self.saved_lbl.setText(f"已保存: {len(self.saved_files)}")
            self.seq_spin.setValue(max(1, int(self.seq_spin.value()) - 1))
            self.status_lbl.setText(f"↺ 已删除 {last.name}")
        except OSError as e:
            QtWidgets.QMessageBox.critical(self, "撤销失败", str(e))

    def _auto_save_all(self):
        if self.pcm is None or not self.candidates:
            QtWidgets.QMessageBox.information(self, "无候选", "请先打开录音并完成检测"); return
        mode_txt = self.mode_cb.currentText()
        cmd, user = self.cmd_cb.currentText(), self.user_edit.text()
        exclude = self.exclude_clip_chk.isChecked()

        # 用最新留白重算削顶
        self._recompute_clip_flags()
        self._recolor_candidates()
        clipped_n = sum(self.cand_clipped)
        to_save = [s for i, s in enumerate(self.candidates)
                   if not (exclude and self.cand_clipped[i])]
        n = len(to_save)

        if exclude:
            clip_line = f"削顶段 {clipped_n} 个 → 已自动排除（波形中灰红标记）\n"
        else:
            clip_line = f"含削顶段 {clipped_n} 个（仍会保存；可事后用 verify_dataset 清理）\n"
        msg = (f"将保存 {n} 个候选段（模式：{mode_txt}）为：\n"
               f"  {cmd}_{user}_xxx.wav  →  {self.outdir_edit.text()}\n\n"
               f"{clip_line}\n继续？")
        if QtWidgets.QMessageBox.question(self, "自动保存确认", msg) != QtWidgets.QMessageBox.Yes:
            return

        outdir = Path(self.outdir_edit.text())
        outdir.mkdir(parents=True, exist_ok=True)
        seq = int(self.seq_spin.value())
        saved = 0
        for s in to_save:
            eff = self._with_padding(s)
            clip = self.pcm[eff.start:eff.end]
            p, seq = self._next_free_path(outdir, cmd, user, seq)
            core.save_wav(p, clip, self.sr)
            self.saved_files.append(p)
            seq += 1
            saved += 1
            if saved % 10 == 0:
                self.status_lbl.setText(f"自动保存中… {saved}/{n}")
                QtWidgets.QApplication.processEvents()
        self.seq_spin.setValue(seq)
        self.saved_lbl.setText(f"已保存: {len(self.saved_files)}")
        skipped = f"，排除削顶 {clipped_n}" if exclude else ""
        self.status_lbl.setText(f"✓ 自动保存完成：{saved}/{n} 段（{mode_txt}）{skipped}")
        QtWidgets.QMessageBox.information(self, "完成", f"已保存 {saved} 段到\n{outdir}")


def main():
    init = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
    app = QtWidgets.QApplication(sys.argv)
    # Fusion 基底：跨平台扁平外观，避免 Windows 原生那套 Win98 风格的下拉/微调箭头
    app.setStyle("Fusion")
    # 确保中文渲染（Windows 自带 Microsoft YaHei；缺失则回退系统默认）
    for fam in ("Microsoft YaHei", "PingFang SC", "Noto Sans CJK SC"):
        if fam in QtGui.QFontDatabase.families():
            app.setFont(QtGui.QFont(fam, 10))
            break
    win = ClipperQtApp(init)
    win.show()
    sys.exit(app.exec())


if __name__ == "__main__":
    main()
