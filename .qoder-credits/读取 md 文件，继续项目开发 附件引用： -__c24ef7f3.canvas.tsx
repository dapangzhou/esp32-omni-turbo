import {
  BarChart,
  Callout,
  ChartComparisonGrid,
  ChartContainer,
  H1,
  LineChart,
  MetricsGrid,
  PieChart,
  ReportSection,
  ReportShell,
  Stack,
  Table,
  Text,
  type MetricItem,
} from "qoder/canvas";

// —— 报告数据契约（由 scripts/lib/breakdown.mjs 产出，plugin 注入）——
interface CatRow {
  key: string;
  label: string;
  tokens: number;
  share: number;
}
interface ToolRow {
  tool: string;
  tokens: number;
  calls: number;
  /** 平均每次调用带来的重发 token；无调用记录时 null（不给 0） */
  perCall?: number | null;
  share: number;
}
interface FileRow {
  attr: string;
  label: string;
  kind: string;
  tool: string | null;
  selfTokens: number;
  reads: number;
  trips: number;
  billed: number;
  /** 单次读取的总代价（含此后每一程重发）；reads=0 时 null */
  perRead?: number | null;
  share: number;
}
interface ReqRow {
  index: number;
  time: string | null;
  ratio: number;
  inputTokens: number;
  /** 代理或转录任一有真值即非 null；两者都没则 null（不写 0） */
  outputTokens?: number | null;
  /** proxy=代理实测 / transcript-tokens=转录 input_tokens / transcript-ratio=转录 ratio×window */
  usageSource?: "proxy" | "transcript-tokens" | "transcript-ratio" | "transcript";
  credits: number;
  originalCredits: number;
  afterCompact: boolean;
}
interface CatChild {
  tool: string | null;
  label: string;
  kind: string | null;
  tokens: number;
  share: number;
  catShare: number;
  trips: number;
}
interface CatDetail {
  key: string;
  label: string;
  tokens: number;
  share: number;
  children: CatChild[];
}
interface SubagentRow {
  agentId: string;
  agentType: string | null;
  description: string | null;
  toolUseId: string | null;
  roundTrips: number;
  billedInputTokens: number;
  peakContextRatio: number;
  credits: number;
  originalCredits: number;
  error: string | null;
}
interface SubagentTotals {
  roundTrips: number;
  billedInputTokens: number;
  credits: number;
  originalCredits: number;
}
interface Subagents {
  scanned: boolean;
  dir: string | null;
  /** 试过的候选目录；用于区分「真没子代理」与「路径没找对」。 */
  probedPaths?: string[];
  /** ok=已汇总 / no-dir=无子代理目录 / dir-empty=目录在但无 agent 文件 / no-usage=有文件但转录无 usage / error=读取抛错 */
  reason?: string;
  count: number;
  items: SubagentRow[];
  totals: SubagentTotals;
  combined: SubagentTotals;
}
/** 逐项可用性：报告里每个数字到底是模型上报的真值、按真值推导、回退默认、手工录入，还是本地根本没有。
 *  v2 旧报告没这个对象，故全部字段可选，读取时一律走默认值（旧报告只可能来自桌面端富转录）。 */
type Avail = "measured" | "derived" | "fallback" | "manual" | "unavailable";
interface Availability {
  credits?: Avail;
  roundTrips?: Avail;
  contextRatio?: Avail;
  tokens?: Avail;
  /** 输出 token：代理或转录 output_tokens 任一有真值即 measured */
  outputTokens?: Avail;
  /** 缓存命中 token：代理或转录 cache_read_input_tokens 任一有真值即 measured */
  cachedTokens?: Avail;
  categoryShare?: Avail;
  toolShare?: Avail;
  fileShare?: Avail;
  systemPrompt?: Avail;
  contextWindow?: Avail;
  compactions?: Avail;
  compactionCost?: Avail;
  model?: Avail;
  title?: Avail;
  toolCalls?: Avail;
  fileReads?: Avail;
  userTurns?: Avail;
  /** 用户压缩阈值：manual 覆盖 → manual；默认 200K → fallback */
  userContextLimit?: Avail;
}
/** 官方 UI 真值（手工录入，来自 .qoder-credits/overrides/<sessionId>.json）。
 *  IDE 端转录不含 usage，本地算不出 Credits，这是唯一的真值通道；绝不覆盖 totals，只并列展示。 */
interface ManualTruth {
  file?: string;
  credits: number | null;
  originalCredits: number | null;
  model: string | null;
  startedAt: string | null;
  endedAt: string | null;
  durationMin: number | null;
  note: string | null;
  /** 手工锁定模型窗口（如 qwen3-max=1000000），优先于 runtime-config / 反推 / fallback */
  contextWindow?: number | null;
  /** 手工指定 Qoder 压缩触发阈值（默认 200000），驱动 peakUserAdvice */
  userContextLimit?: number | null;
  /** 本地 credits ÷ 官方真值。有子代理时拿 combined 比（官方 UI 扣费 = 主链 + 子代理），
   *  否则覆盖率会被系统性低估（实测 ca2f7834：主链比 0.46、combined 比 0.89）。 */
  localCoverage?: number | null;
  /** main=只比主链 / combined=比主链+子代理 */
  localScope?: "main" | "combined";
  /** 参与对账的本地 credits（按 localScope 取 totals.credits 或 subagents.combined.credits） */
  localCredits?: number | null;
}
/** 峰值占比的「该不该压」结论。阈值算在数据层（breakdown.mjs peakAdvice），
 *  这里只管展示——否则 Canvas 与终端各持一套阈值迟早走偏。tone 直接喂 Callout。 */
interface PeakAdvice {
  level: "low" | "mid" | "sweet" | "high" | "over";
  tone: "info" | "success" | "warning" | "danger";
  text: string;
}
/** 一次压缩 = 一笔普通模型调用（整份上下文当 prompt、摘要当 completion），是会话里单笔最贵的开销。
 *  pre/post 是客户端自估口径；proxy 是能在代理日志里唯一对上时回填的供应商实测值，对不上就 null。 */
interface CompactionEvent {
  index: number;
  at: string | null;
  trigger: string | null;
  preTokens: number | null;
  postTokens: number | null;
  messagesSummarized: number | null;
  /** 压缩后首轮的往返序号与实测输入 = 压缩把上下文压到的地板 */
  nextRequestIndex: number | null;
  nextInputTokens: number | null;
  savedTokens: number | null;
  /** 数据层归一后的生效值：有代理实测就用实测，否则是客户端自估。
   *  渲染端直接取这两个，别自己按 proxy 分支——否则会与合计的口径分叉。 */
  effectiveInputTokens?: number | null;
  effectiveOutputTokens?: number | null;
  proxy?: {
    promptTokens: number;
    completionTokens: number;
    cachedTokens: number | null;
    ms: number | null;
    matchedBy: string;
  } | null;
}
interface CompactionCost {
  count: number;
  items: CompactionEvent[];
  /** measured = items 里有几笔拿到了供应商实测（其余为客户端自估） */
  totals: { preTokens: number; postTokens: number; savedTokens: number; measured?: number };
}
/** 链路健康度：代理覆盖率 + 最近记录时间 + 最近若干笔的三方归因计数。
 *  逐笔明细属于排障（CLI --request-log），报告只给一行结论。 */
interface LinkHealth {
  matched: number;
  requests: number;
  coverage: number;
  /** proxy / transcript-tokens / transcript-ratio / mixed / transcript（v3 旧报告）/ null */
  usageSource?: "proxy" | "transcript-tokens" | "transcript-ratio" | "mixed" | "transcript" | null;
  /** 三档拆分：代理实测 / 转录 input_tokens / 转录 ratio×window */
  breakdown?: { proxy: number; transcriptTokens: number; transcriptRatio: number };
  logRecords?: number;
  lastRecordAt?: string | null;
  /** 参与归因的最近笔数；0 = 运行中的代理是旧版或还没记到诊断 */
  recentRequests?: number;
  proxyErrors?: number | null;
  upstreamRejected?: number | null;
  aborted?: number | null;
  truncated?: number | null;
  noUsage?: number | null;
  slowestMs?: number | null;
  /** 被更新流量推翻的那条陈旧拉起失败记录；null = 没有 */
  supersededFailure?: { error: string; port?: number; at?: string | null } | null;
}
interface Report {
  schemaVersion: number;
  generatedAt: string;
  pluginVersion?: string;
  /** 转录来自哪一代客户端：桌面端富转录有 usage 真值，IDE 端精简转录没有。v2 旧报告无此字段。 */
  source?: "desktop-rich" | "ide-lite" | "unknown";
  /** usage 数字的来源：proxy=代理实测 / transcript-tokens=转录 input_tokens 真值 /
   *  transcript-ratio=转录 ratio×window 推导 / mixed=多档混合 / transcript=v3 旧报告兼容。无 usage 时 null。 */
  usageSource?: "proxy" | "transcript-tokens" | "transcript-ratio" | "mixed" | "transcript" | null;
  /** 可直接粘贴执行的插件入口命令（generate.mjs 用 proxy.mjs 的 selfCmd() 注入）。
   *  Windows 上是插件自带启动器的绝对路径，不要求用户装 Node；模板是静态文本，拿不到就只能硬编码。 */
  selfCmd?: string | null;
  /** 链路健康度一行结论（逐笔明细留给 CLI --request-log） */
  linkHealth?: LinkHealth | null;
  /** 代理 join 诊断（lib/proxylog.mjs）+ 配置/状态（generate.mjs 注入） */
  proxy?: {
    matched: number;
    requests: number;
    /** 三档拆分：代理实测 / 转录 input_tokens / 转录 ratio×window */
    breakdown?: { proxy: number; transcriptTokens: number; transcriptRatio: number };
    logPath?: string;
    logExists?: boolean;
    logRecords?: number;
    /** config.json 里 upstream 合法 = 用户已配置代理 */
    configured?: boolean;
    enabled?: boolean;
    port?: number;
    /** 最近一条代理记录的时间；null = 从无流量 */
    lastRecordAt?: string | null;
    /** 已配置但长期零流量（多半已改回官方模型）——软提示可 --stop-proxy */
    dormant?: boolean;
    /** 最近一次自动拉起失败（如端口被占）；ok 时为 null */
    status?: { error: string; port?: number; at?: string | null } | null;
    /** status 那条失败记录是否已被更新的流量推翻（代理在它之后还记到了流量）。
     *  status.json 只写不清，陈旧失败会把用户推去改本来正确的 Base URL，故必须判掉。 */
    statusSuperseded?: boolean;
  };
  availability?: Availability;
  manual?: ManualTruth | null;
  session: {
    id: string | null;
    title: string | null;
    /** custom-title / first-user / session-id —— 令产物文件名可解释 */
    titleSource?: string;
    model: string | null;
    /** runtime-config / manual / unavailable */
    modelSource?: string;
    cwd: string | null;
    turns: number;
    roundTrips: number;
    compactions: number;
    startedAt: string | null;
    endedAt: string | null;
  };
  context: {
    contextWindow: number;
    /** runtime-config=实测 / derived-from-usage=从 usage 反推 / manual=ManualTruth 手工锁定 /
     *  fallback=读不到静默回退 200000 / caller=调用方传入（旧枚举，兼容）。
     *  报告里每个 token 数字都要乘它，回退时必须标出来。 */
    contextWindowSource?: string;
    systemPromptTokens: number;
    netContextTokens: number;
    /** 峰值 = 当前窗口口径：自最近一次压缩起算，压缩边界处归零重新累积 */
    peakContextTokens: number;
    peakContextRatio: number;
    /** 本场历史峰值（跨压缩）；整场没压缩过时与上面相等 */
    peakSessionTokens?: number;
    peakSessionRatio?: number;
    /** 历史峰值是否值得单独交代（与当前窗口峰值相差 ≥1 个百分点），渲染端直接取用不再自判 */
    peakSessionNotable?: boolean;
    /** 峰值占比的「该不该压」结论（对模型窗口）；无有效占比时 null */
    peakAdvice?: PeakAdvice | null;
    /** 用户压缩阈值（Qoder 自动触发点），与模型窗口独立。默认 200000，ManualTruth 可覆盖 */
    userContextLimit?: number;
    /** default=内置 200K / manual=overrides 手写 / config=插件配置 / derived=实测反推 */
    userContextLimitSource?: "default" | "manual" | "config" | "derived";
    /** peakContextTokens ÷ userContextLimit */
    peakUserRatio?: number;
    /** 对用户阈值的「快自动压缩了吗」结论；与 peakAdvice 可矛盾（模型窗口未满但用户阈值已超） */
    peakUserAdvice?: PeakAdvice | null;
    /** v3.2 当前占用头条口径：段内单调递增 ⇒ 峰值≡当前，故以 netContextTokens 作头条，peak 退灰字 */
    currentContextTokens?: number;
    netUserRatio?: number;
    netUserAdvice?: PeakAdvice | null;
    netWindowRatio?: number;
    /** v3.2 自动压缩自校准：本场 trigger=auto 的实际触发点（无需外部配置）与「阈值是否被强制」判定 */
    observedAutoCompactions?: number;
    observedAutoTriggerTokens?: number | null;
    autoTriggerRatio?: number | null;
    thresholdNotEnforced?: boolean;
  };
  totals: {
    billedInputTokens: number;
    netContextTokens: number;
    peakContextTokens: number;
    amplification: number;
    attributedTokens: number;
    coverage: number;
    credits: number;
    originalCredits: number;
    /** 输出 token 总量：仅代理路径有真值，否则 0 且 availability.outputTokens=unavailable */
    outputTokens?: number;
    /** 供应商上下文缓存命中的那部分 prompt：仅代理路径有真值 */
    cachedTokens?: number;
    cachedTrips?: number;
    /** 缓存命中 ÷ 计费输入总量（全局实测约 91.5%：重复叠加的前缀正是缓存的命中对象） */
    cachedShare?: number;
    /** 两个不依赖 usage 的计数，IDE 端占比全缺时仍有可展示的真值 */
    toolCalls?: number;
    fileReads?: number;
  };
  /** credits 的分子到底覆盖了多少：与计费输入总量并排展示时，部分覆盖不说就等于把局部真值当全量。 */
  creditsCoverage?: {
    /** 真正累加进 totals.credits 的往返数 */
    trips: number;
    roundTrips: number;
    /** 这些往返的计费输入之和 */
    tokens: number;
    tokenShare: number;
    /** trips === roundTrips：全覆盖时不必再啰嗦覆盖范围 */
    full: boolean;
  };
  /** 压缩单笔成本（此前只显示「压缩 N 次」，而它是会话里单笔最贵的调用） */
  compactionCost?: CompactionCost;
  byCategory: CatRow[];
  byCategoryDetail: CatDetail[];
  byTool: ToolRow[];
  byFile: FileRow[];
  byRequest: ReqRow[];
  subagents?: Subagents;
  identity: { sumAttributed: number; billedInputTokens: number; absDiff: number; ok: boolean | null };
}

// 注入点：下一行的 REPORT 初值会被 render-canvas.mjs 按整行替换为真实报告 JSON。
const REPORT = {"schemaVersion":3.2,"generatedAt":"2026-12-18T10:37:51.142Z","source":"desktop-rich","usageSource":"transcript-tokens","availability":{"credits":"unavailable","roundTrips":"measured","contextRatio":"measured","tokens":"measured","outputTokens":"measured","cachedTokens":"measured","categoryShare":"derived","toolShare":"derived","fileShare":"derived","systemPrompt":"derived","contextWindow":"measured","compactions":"measured","compactionCost":"measured","model":"measured","title":"measured","toolCalls":"measured","fileReads":"measured","userTurns":"measured","userContextLimit":"fallback"},"session":{"id":"c24ef7f3-6001-444d-b8e7-06af8805c0c5","title":"读取 md 文件，继续项目开发 附件引用： - ","titleSource":"first-user","model":"qoder-custom-2dce7eb8-29c6-4543-acf1-f73ff45d2b4d/deepseek-v4.1-flash","modelSource":"runtime-config","cwd":"/Users/zhouzhongwei/Desktop/ESP32 项目开发","turns":10,"roundTrips":260,"compactions":0,"startedAt":"2026-12-17T13:16:20.400Z","endedAt":"2026-12-18T10:37:50.869Z"},"context":{"contextWindow":1000000,"contextWindowSource":"runtime-config","systemPromptTokens":11900,"netContextTokens":681991,"peakContextTokens":681991,"peakContextRatio":0.681991,"peakSessionTokens":681991,"peakSessionRatio":0.681991,"peakSessionNotable":false,"peakAdvice":{"level":"sweet","tone":"success","text":"正处性价比区间（65–85%）。此时压一次每轮省得最多，且第一轮就回本"},"userContextLimit":1000000,"userContextLimitSource":"config","peakUserRatio":0.681991,"peakUserAdvice":{"level":"sweet","tone":"success","text":"正处性价比区间（65–85%）。此时压一次每轮省得最多，且第一轮就回本"},"currentContextTokens":681991,"netUserRatio":0.681991,"netUserAdvice":{"level":"sweet","tone":"success","text":"正处性价比区间（65–85%）。此时压一次每轮省得最多，且第一轮就回本"},"netWindowRatio":0.681991,"observedAutoCompactions":0,"observedAutoTriggerTokens":null,"autoTriggerRatio":null,"thresholdNotEnforced":false},"totals":{"billedInputTokens":105167034,"netContextTokens":681991,"peakContextTokens":681991,"amplification":154.21,"attributedTokens":105167034,"coverage":1,"credits":0,"originalCredits":0,"outputTokens":370891,"cachedTokens":103637820,"cachedTrips":260,"cachedShare":0.9854591886655281,"toolCalls":417,"fileReads":191},"creditsCoverage":{"trips":0,"roundTrips":260,"tokens":0,"tokenShare":0,"full":false},"compactionCost":{"count":0,"items":[],"totals":{"preTokens":0,"postTokens":0,"savedTokens":0,"measured":0}},"proxy":{"matched":0,"requests":260,"breakdown":{"proxy":0,"transcriptTokens":260,"transcriptRatio":0},"logPath":"/Users/zhouzhongwei/.qoder-credits-proxy/usage.jsonl","logExists":false,"logRecords":0,"configured":false,"enabled":false,"port":49787,"lastRecordAt":null,"dormant":false,"status":null,"statusSuperseded":false},"byCategory":[{"key":"tool_result","label":"工具返回","tokens":64652254,"share":0.614757791899357},{"key":"system","label":"系统提示词","tokens":3094000,"share":0.029419865544558384},{"key":"assistant_thinking","label":"模型思考","tokens":10989293,"share":0.1044937003215831},{"key":"assistant_tool_use","label":"工具调用","tokens":8305475,"share":0.07897413393300351},{"key":"assistant_text","label":"模型回复","tokens":1121821,"share":0.010667039812494354},{"key":"user_input","label":"用户输入","tokens":1357850,"share":0.012911369796371744},{"key":"attachment","label":"附件/技能","tokens":15646341,"share":0.14877609869262085}],"byCategoryDetail":[{"key":"tool_result","label":"工具返回","tokens":64652254,"share":0.614757791899357,"children":[{"tool":"Bash","label":"（无路径）","kind":"shell","tokens":21875244,"share":0.20800476205517338,"catShare":0.3383523800691024,"trips":32833},{"tool":"Read","label":"/tmp/orb_crop.png","kind":"read","tokens":2416502,"share":0.02297775143109235,"catShare":0.03737691776154677,"trips":47},{"tool":"Read","label":"/tmp/mhxy_prog1.jpg","kind":"read","tokens":2053302,"share":0.019524196931493987,"catShare":0.03175916952784281,"trips":110},{"tool":"Read","label":"/tmp/mhxy_now.jpg","kind":"read","tokens":1970915,"share":0.018740809405273038,"catShare":0.03048486680806663,"trips":134},{"tool":"Read","label":"/tmp/mhxy_prog2.jpg","kind":"read","tokens":1939406,"share":0.018441196730149902,"catShare":0.029997499784710238,"trips":108},{"tool":"Read","label":"/tmp/mhxy_now2.jpg","kind":"read","tokens":1822712,"share":0.01733159351068837,"catShare":0.028192556058770146,"trips":131},{"tool":"Read","label":"PROJECT_OVERVIEW.md","kind":"read","tokens":1795737,"share":0.017075090124430817,"catShare":0.027775313057319017,"trips":259},{"tool":"Read","label":"/tmp/after_tap.jpg","kind":"read","tokens":1607036,"share":0.015280791832766186,"catShare":0.024856605372263148,"trips":120},{"tool":"Read","label":"/tmp/pet_shop2.jpg","kind":"read","tokens":1519469,"share":0.014448152228870957,"catShare":0.02350218642082098,"trips":86},{"tool":"Read","label":"/tmp/pet_shop3.jpg","kind":"read","tokens":1466324,"share":0.013942806633080417,"catShare":0.022680162523849745,"trips":84},{"tool":"Read","label":"/tmp/after_close2.jpg","kind":"read","tokens":1455008,"share":0.0138352127550444,"catShare":0.0225051442004486,"trips":90},{"tool":"Read","label":"/tmp/orb_grid.png","kind":"read","tokens":1378962,"share":0.013112113461465538,"catShare":0.02132890974989406,"trips":41},{"tool":"Read","label":"/tmp/orb_grid2.png","kind":"read","tokens":1378605,"share":0.013108715255161192,"catShare":0.021323382034183706,"trips":38},{"tool":"Read","label":"/tmp/tap_a.jpg","kind":"read","tokens":1331444,"share":0.012660275751521215,"catShare":0.020593924824288932,"trips":82},{"tool":"Read","label":"/tmp/loop_now.jpg","kind":"read","tokens":1301794,"share":0.012378350661717928,"catShare":0.020135329433521698,"trips":101},{"tool":null,"label":"其他 66 项","kind":null,"tokens":19339794,"share":0.18389597313143766,"catShare":0.299135652373388,"trips":30143}]},{"key":"system","label":"系统提示词","tokens":3094000,"share":0.029419865544558384,"children":[]},{"key":"assistant_thinking","label":"模型思考","tokens":10989293,"share":0.1044937003215831,"children":[]},{"key":"assistant_tool_use","label":"工具调用","tokens":8305475,"share":0.07897413393300351,"children":[{"tool":"Bash","label":"（无路径）","kind":"shell","tokens":2550580,"share":0.02425265826468932,"catShare":0.3070962232427099,"trips":32833},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni-idf/main/wifi_portal.h","kind":"write","tokens":853010,"share":0.008110998899136124,"catShare":0.1027044995012793,"trips":794},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni/esp32_omni/esp32_omni.ino","kind":"write","tokens":682366,"share":0.006488404584557295,"catShare":0.08215860385454347,"trips":5863},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni/esp32_omni/wifi_portal.h","kind":"write","tokens":601641,"share":0.0057208150184085965,"catShare":0.07243909788566674,"trips":601},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/host-cli/internal/omni/client.go","kind":"write","tokens":579562,"share":0.0055108713241079745,"catShare":0.06978071236315218,"trips":2674},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni-idf/main/main.cpp","kind":"write","tokens":557950,"share":0.0053053662934573545,"catShare":0.06717853085869964,"trips":5683},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/test_skills.py","kind":"write","tokens":321007,"share":0.0030523499807826515,"catShare":0.03864999625538237,"trips":546},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/voice_daemon.py","kind":"write","tokens":282862,"share":0.002689648442825318,"catShare":0.034057333824097896,"trips":1514},{"tool":"Edit","label":"PROJECT_OVERVIEW.md","kind":"write","tokens":269305,"share":0.0025607382220428354,"catShare":0.03242502442907697,"trips":921},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/skills.py","kind":"write","tokens":247321,"share":0.002351697539911851,"catShare":0.02977807318415011,"trips":1140},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tests/test_backends.py","kind":"write","tokens":202745,"share":0.0019278371327483034,"catShare":0.02441099429319167,"trips":600},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/host-cli/internal/omni/client_test.go","kind":"write","tokens":202506,"share":0.0019255698991598482,"catShare":0.024382285734128793,"trips":412},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tasks.py","kind":"write","tokens":180856,"share":0.0017197019532835724,"catShare":0.02177550886145146,"trips":456},{"tool":"Agent","label":"（无路径）","kind":"other","tokens":145816,"share":0.0013865178730112372,"catShare":0.01755660751135895,"trips":191},{"tool":"Edit","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/backends.py","kind":"write","tokens":144562,"share":0.001374589956936171,"catShare":0.017405571780024623,"trips":612},{"tool":null,"label":"其他 66 项","kind":null,"tokens":483386,"share":0.0045963685479451484,"catShare":0.05820093642108703,"trips":9567}]},{"key":"assistant_text","label":"模型回复","tokens":1121821,"share":0.010667039812494354,"children":[]},{"key":"user_input","label":"用户输入","tokens":1357850,"share":0.012911369796371744,"children":[]},{"key":"attachment","label":"附件/技能","tokens":15646341,"share":0.14877609869262085,"children":[]}],"byTool":[{"tool":"Read","tokens":42290372,"calls":62,"perCall":682103,"share":0.4021257413103365},{"tool":"Bash","tokens":24425824,"calls":219,"perCall":111533,"share":0.232257420319863},{"tool":"Edit","tokens":5977177,"calls":127,"perCall":47064,"share":0.056835083514407726},{"tool":"Agent","tokens":176793,"calls":1,"perCall":176793,"share":0.0016810699953160172},{"tool":"AskUserQuestion","tokens":65888,"calls":1,"perCall":65888,"share":0.0006265034766316273},{"tool":"TaskStop","tokens":9762,"calls":3,"perCall":3254,"share":0.00009282622933930228},{"tool":"Skill","tokens":6448,"calls":2,"perCall":3224,"share":0.00006131351925367447},{"tool":"Write","tokens":5465,"calls":2,"perCall":2733,"share":0.00005196746722470531}],"byFile":[{"attr":"file:/tmp/orb_crop.png","label":"/tmp/orb_crop.png","kind":"read","tool":"Read","selfTokens":148431,"reads":1,"trips":94,"billed":2416632,"perRead":2416632,"share":0.022978989931940936},{"attr":"file:/Users/zhouzhongwei/Desktop/ESP32 项目开发/PROJECT_OVERVIEW.md","label":"PROJECT_OVERVIEW.md","kind":"read","tool":"Read","selfTokens":11569,"reads":9,"trips":2360,"billed":2099817,"perRead":233313,"share":0.01996649767004921},{"attr":"file:/tmp/mhxy_prog1.jpg","label":"/tmp/mhxy_prog1.jpg","kind":"read","tool":"Read","selfTokens":38045,"reads":1,"trips":220,"billed":2053788,"perRead":2053788,"share":0.019528816706769613},{"attr":"file:/tmp/mhxy_now.jpg","label":"/tmp/mhxy_now.jpg","kind":"read","tool":"Read","selfTokens":25770,"reads":1,"trips":268,"billed":1971527,"perRead":1971527,"share":0.018746629080579384},{"attr":"file:/tmp/mhxy_prog2.jpg","label":"/tmp/mhxy_prog2.jpg","kind":"read","tool":"Read","selfTokens":37111,"reads":1,"trips":216,"billed":1939876,"perRead":1939876,"share":0.018445670094673954},{"attr":"file:/tmp/mhxy_now2.jpg","label":"/tmp/mhxy_now2.jpg","kind":"read","tool":"Read","selfTokens":24821,"reads":1,"trips":262,"billed":1823373,"perRead":1823373,"share":0.017337880159954706},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni-idf/main/main.cpp","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni-idf/main/main.cpp","kind":"read","tool":"Read","selfTokens":9498,"reads":30,"trips":13716,"billed":1791945,"perRead":59731,"share":0.01703903362101691},{"attr":"file:/tmp/after_tap.jpg","label":"/tmp/after_tap.jpg","kind":"read","tool":"Read","selfTokens":25493,"reads":1,"trips":240,"billed":1607603,"perRead":1607603,"share":0.015286188439519243},{"attr":"file:/tmp/pet_shop2.jpg","label":"/tmp/pet_shop2.jpg","kind":"read","tool":"Read","selfTokens":42643,"reads":1,"trips":172,"billed":1519790,"perRead":1519790,"share":0.01445120222113206},{"attr":"file:/tmp/pet_shop3.jpg","label":"/tmp/pet_shop3.jpg","kind":"read","tool":"Read","selfTokens":42625,"reads":1,"trips":168,"billed":1466633,"perRead":1466633,"share":0.013945751190516538},{"attr":"file:/tmp/after_close2.jpg","label":"/tmp/after_close2.jpg","kind":"read","tool":"Read","selfTokens":38008,"reads":1,"trips":180,"billed":1455353,"perRead":1455353,"share":0.013838489602192888},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni-idf/main/wifi_portal.h","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni-idf/main/wifi_portal.h","kind":"read","tool":"Read","selfTokens":8217,"reads":5,"trips":2034,"billed":1403951,"perRead":280790,"share":0.013349725372666868},{"attr":"file:/tmp/orb_grid.png","label":"/tmp/orb_grid.png","kind":"read","tool":"Read","selfTokens":98793,"reads":1,"trips":82,"billed":1379074,"perRead":1379074,"share":0.013113175332272761},{"attr":"file:/tmp/orb_grid2.png","label":"/tmp/orb_grid2.png","kind":"read","tool":"Read","selfTokens":106919,"reads":1,"trips":76,"billed":1378721,"perRead":1378721,"share":0.01310981878558207},{"attr":"file:/tmp/tap_a.jpg","label":"/tmp/tap_a.jpg","kind":"read","tool":"Read","selfTokens":40071,"reads":1,"trips":164,"billed":1331710,"perRead":1331710,"share":0.012662803824955859},{"attr":"file:/tmp/loop_now.jpg","label":"/tmp/loop_now.jpg","kind":"read","tool":"Read","selfTokens":27929,"reads":1,"trips":202,"billed":1302167,"perRead":1302167,"share":0.012381897340035098},{"attr":"file:/tmp/pet_shop.jpg","label":"/tmp/pet_shop.jpg","kind":"read","tool":"Read","selfTokens":33768,"reads":1,"trips":176,"billed":1247290,"perRead":1247290,"share":0.011860085890813686},{"attr":"file:/tmp/buy_a.jpg","label":"/tmp/buy_a.jpg","kind":"read","tool":"Read","selfTokens":38724,"reads":1,"trips":160,"billed":1244146,"perRead":1244146,"share":0.011830186698837402},{"attr":"file:/tmp/after_stop2.jpg","label":"/tmp/after_stop2.jpg","kind":"read","tool":"Read","selfTokens":28027,"reads":1,"trips":188,"billed":1154528,"perRead":1154528,"share":0.010978040340540143},{"attr":"file:/tmp/after_close_map.jpg","label":"/tmp/after_close_map.jpg","kind":"read","tool":"Read","selfTokens":28168,"reads":1,"trips":184,"billed":1118663,"perRead":1118663,"share":0.010637013871210894},{"attr":"file:/tmp/submit_a.jpg","label":"/tmp/submit_a.jpg","kind":"read","tool":"Read","selfTokens":35578,"reads":1,"trips":152,"billed":1068183,"perRead":1068183,"share":0.01015701137058456},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni/esp32_omni/wifi_portal.h","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni/esp32_omni/wifi_portal.h","kind":"read","tool":"Read","selfTokens":5844,"reads":6,"trips":2490,"billed":945220,"perRead":157537,"share":0.008987799643011525},{"attr":"file:/tmp/mhxy_roi.png","label":"/tmp/mhxy_roi.png","kind":"read","tool":"Read","selfTokens":13110,"reads":1,"trips":254,"billed":912853,"perRead":912853,"share":0.00868002820842285},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/host-cli/internal/omni/client.go","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/host-cli/internal/omni/client.go","kind":"read","tool":"Read","selfTokens":5502,"reads":14,"trips":5770,"billed":872792,"perRead":62342,"share":0.008299101616952948},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni/esp32_omni/esp32_omni.ino","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/esp32-omni/esp32_omni/esp32_omni.ino","kind":"write","tool":"Edit","selfTokens":4873,"reads":27,"trips":11726,"billed":828783,"perRead":30696,"share":0.007880638650537775},{"attr":"file:/tmp/run2_a.jpg","label":"/tmp/run2_a.jpg","kind":"read","tool":"Read","selfTokens":26963,"reads":1,"trips":144,"billed":755147,"perRead":755147,"share":0.007180455126633252},{"attr":"file:/tmp/run2_b.jpg","label":"/tmp/run2_b.jpg","kind":"read","tool":"Read","selfTokens":25837,"reads":1,"trips":140,"billed":698171,"perRead":698171,"share":0.006638689159372923},{"attr":"file:/tmp/run2_c.jpg","label":"/tmp/run2_c.jpg","kind":"read","tool":"Read","selfTokens":26730,"reads":1,"trips":136,"billed":696573,"perRead":696573,"share":0.0066234895161047655},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/README.md","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/README.md","kind":"read","tool":"Read","selfTokens":4838,"reads":3,"trips":792,"billed":632744,"perRead":210915,"share":0.0060165614538973886},{"attr":"file:/tmp/buy_b.jpg","label":"/tmp/buy_b.jpg","kind":"read","tool":"Read","selfTokens":20260,"reads":1,"trips":156,"billed":629394,"perRead":629394,"share":0.005984710606703706},{"attr":"file:/tmp/run3_loop.jpg","label":"/tmp/run3_loop.jpg","kind":"read","tool":"Read","selfTokens":26164,"reads":1,"trips":118,"billed":569029,"perRead":569029,"share":0.005410712330492934},{"attr":"file:/tmp/tap_b.jpg","label":"/tmp/tap_b.jpg","kind":"read","tool":"Read","selfTokens":17040,"reads":1,"trips":164,"billed":566303,"perRead":566303,"share":0.005384796415793166},{"attr":"file:/Users/zhouzhongwei/.qoder-cn/projects/-Users-zhouzhongwei-Desktop-ESP32-----/memory/mhxy-code-audit-findings.md","label":"/Users/zhouzhongwei/.qoder-cn/projects/-Users-zhouzhongwei-Desktop-ESP32-----/memory/mhxy-code-audit-findings.md","kind":"read","tool":"Read","selfTokens":2161,"reads":1,"trips":518,"billed":465019,"perRead":465019,"share":0.004421721960322949},{"attr":"file:/tmp/run3_e.jpg","label":"/tmp/run3_e.jpg","kind":"read","tool":"Read","selfTokens":25660,"reads":1,"trips":102,"billed":463015,"perRead":463015,"share":0.004402667140568741},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/voice_daemon.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/voice_daemon.py","kind":"write","tool":"Edit","selfTokens":3536,"reads":9,"trips":3384,"billed":461471,"perRead":51275,"share":0.004387979915333014},{"attr":"file:/tmp/use_orb.jpg","label":"/tmp/use_orb.jpg","kind":"read","tool":"Read","selfTokens":25496,"reads":1,"trips":98,"billed":437370,"perRead":437370,"share":0.004158811579005892},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tests/test_backends.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tests/test_backends.py","kind":"read","tool":"Read","selfTokens":2779,"reads":4,"trips":1606,"billed":423143,"perRead":105786,"share":0.004023530750201969},{"attr":"file:/tmp/run3_b.jpg","label":"/tmp/run3_b.jpg","kind":"read","tool":"Read","selfTokens":19992,"reads":1,"trips":114,"billed":415886,"perRead":415886,"share":0.003954528392618078},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/test_skills.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/test_skills.py","kind":"read","tool":"Read","selfTokens":2865,"reads":4,"trips":1490,"billed":398523,"perRead":99631,"share":0.0037894327453180513},{"attr":"file:/tmp/after_closepop.jpg","label":"/tmp/after_closepop.jpg","kind":"read","tool":"Read","selfTokens":25807,"reads":1,"trips":86,"billed":379953,"perRead":379953,"share":0.0036128561405305453},{"attr":"file:/tmp/run3_d.jpg","label":"/tmp/run3_d.jpg","kind":"read","tool":"Read","selfTokens":18516,"reads":1,"trips":106,"billed":350906,"perRead":350906,"share":0.00333665207711987},{"attr":"file:/tmp/orb_now.jpg","label":"/tmp/orb_now.jpg","kind":"read","tool":"Read","selfTokens":24513,"reads":1,"trips":80,"billed":333403,"perRead":333403,"share":0.0031702245168259814},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tasks.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tasks.py","kind":"read","tool":"Read","selfTokens":3273,"reads":6,"trips":1830,"billed":315623,"perRead":52604,"share":0.0030011555808104585},{"attr":"file:/tmp/use_orb3.jpg","label":"/tmp/use_orb3.jpg","kind":"read","tool":"Read","selfTokens":25300,"reads":1,"trips":72,"billed":309478,"perRead":309478,"share":0.0029427290510877367},{"attr":"file:/Users/zhouzhongwei/.qoder-cn/projects/-Users-zhouzhongwei-Desktop-ESP32-----/memory/mhxy-route-a-roadmap.md","label":"/Users/zhouzhongwei/.qoder-cn/projects/-Users-zhouzhongwei-Desktop-ESP32-----/memory/mhxy-route-a-roadmap.md","kind":"read","tool":"Read","selfTokens":1433,"reads":1,"trips":518,"billed":308363,"perRead":308363,"share":0.0029321275192701448},{"attr":"file:/tmp/run3_c.jpg","label":"/tmp/run3_c.jpg","kind":"read","tool":"Read","selfTokens":14799,"reads":1,"trips":110,"billed":294083,"perRead":294083,"share":0.002796338265172095},{"attr":"file:/tmp/run4_a.jpg","label":"/tmp/run4_a.jpg","kind":"read","tool":"Read","selfTokens":26566,"reads":1,"trips":64,"billed":290185,"perRead":290185,"share":0.002759275986779302},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/host-cli/internal/omni/client_test.go","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/host-cli/internal/omni/client_test.go","kind":"read","tool":"Read","selfTokens":1828,"reads":3,"trips":1238,"billed":287018,"perRead":95673,"share":0.0027291646100577258},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/skills.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/voice-daemon/skills.py","kind":"write","tool":"Edit","selfTokens":1906,"reads":6,"trips":2280,"billed":271410,"perRead":45235,"share":0.0025807555900128967},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/backends.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/backends.py","kind":"read","tool":"Read","selfTokens":1686,"reads":4,"trips":1634,"billed":261156,"perRead":65289,"share":0.00248325236989826},{"attr":"file:/tmp/use_orb2.jpg","label":"/tmp/use_orb2.jpg","kind":"read","tool":"Read","selfTokens":15325,"reads":1,"trips":90,"billed":237514,"perRead":237514,"share":0.002258448011018361},{"attr":"file:/tmp/crop_roi.png","label":"/tmp/crop_roi.png","kind":"read","tool":"Read","selfTokens":5489,"reads":1,"trips":192,"billed":234562,"perRead":234562,"share":0.002230372375919124},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/third_party/Maa_MHXY_MG/resource/base/image/zonghe/ditu_jiemian_panduan.png","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/third_party/Maa_MHXY_MG/resource/base/image/zonghe/ditu_jiemian_panduan.png","kind":"read","tool":"Read","selfTokens":4173,"reads":1,"trips":192,"billed":178325,"perRead":178325,"share":0.001695635621189745},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/host-cli/cmd/phone-turbo/omni_cmd.go","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/host-cli/cmd/phone-turbo/omni_cmd.go","kind":"write","tool":"Edit","selfTokens":831,"reads":2,"trips":832,"billed":132154,"perRead":66077,"share":0.0012566089830651718},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/.superpowers/sdd/2026-12-17-api-token-guard/progress.md","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/.superpowers/sdd/2026-12-17-api-token-guard/progress.md","kind":"read","tool":"Read","selfTokens":474,"reads":2,"trips":678,"billed":54691,"perRead":27345,"share":0.0005200358365990719},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tests/test_tuning.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tests/test_tuning.py","kind":"read","tool":"Read","selfTokens":7961,"reads":7,"trips":246,"billed":52675,"perRead":7525,"share":0.0005008665334679921},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tuning.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tuning.py","kind":"write","tool":"Edit","selfTokens":2125,"reads":4,"trips":118,"billed":11635,"perRead":2909,"share":0.00011063355476782186},{"attr":"file:/tmp/back_test.jpg","label":"/tmp/back_test.jpg","kind":"read","tool":"Read","selfTokens":1138,"reads":1,"trips":48,"billed":9457,"perRead":9457,"share":0.0000899269879599923},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tests/test_shimen_fast.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/tests/test_shimen_fast.py","kind":"write","tool":"Edit","selfTokens":1065,"reads":2,"trips":72,"billed":6726,"perRead":3363,"share":0.00006395644550391177},{"attr":"file:/Users/zhouzhongwei/Desktop/ESP32 项目开发/docs/superpowers/notes/2026-12-17-mhxy-shimen-run.md","label":"docs/superpowers/notes/2026-12-17-mhxy-shimen-run.md","kind":"write","tool":"Write","selfTokens":1773,"reads":1,"trips":10,"billed":3223,"perRead":3223,"share":0.00003064682208662187},{"attr":"file:/Users/zhouzhongwei/Desktop/ESP32 项目开发/PROJECT_SUMMARY.md","label":"PROJECT_SUMMARY.md","kind":"write","tool":"Write","selfTokens":6129,"reads":1,"trips":2,"billed":2242,"perRead":2242,"share":0.000021320645138083437},{"attr":"file:/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/shimen_fast.py","label":"/Users/zhouzhongwei/Desktop/esp32-mhxy-route-b/tools/mhxy/shimen_fast.py","kind":"write","tool":"Edit","selfTokens":359,"reads":2,"trips":64,"billed":2024,"perRead":1012,"share":0.000019246010550110988}],"byAttr":[{"attr":"tool_result|Read","tokens":42173256,"share":0.4010121312721723},{"attr":"tool_result|Bash","tokens":21875244,"share":0.20800476205517338},{"attr":"attachment","tokens":15646341,"share":0.14877609869262085},{"attr":"assistant_thinking","tokens":10989293,"share":0.1044937003215831},{"attr":"tool_use|Edit","tokens":5419487,"share":0.051532180655756425},{"attr":"system","tokens":3094000,"share":0.029419865544558384},{"attr":"tool_use|Bash","tokens":2550580,"share":0.02425265826468932},{"attr":"user_input","tokens":1357850,"share":0.012911369796371744},{"attr":"assistant_text","tokens":1121821,"share":0.010667039812494354},{"attr":"tool_result|Edit","tokens":557691,"share":0.005302902858651538},{"attr":"tool_use|Agent","tokens":145816,"share":0.0013865178730112372},{"attr":"tool_use|Read","tokens":117115,"share":0.001113610038162207},{"attr":"tool_use|AskUserQuestion","tokens":63829,"share":0.0006069252429868888},{"attr":"tool_result|Agent","tokens":30977,"share":0.0002945521223047794},{"attr":"tool_result|TaskStop","tokens":9372,"share":0.00008911179001174368},{"attr":"tool_use|Write","tokens":5357,"share":0.000050936335405803935},{"attr":"tool_result|Skill","tokens":3546,"share":0.00003372243558952091},{"attr":"tool_use|Skill","tokens":2902,"share":0.000027591083664153565},{"attr":"tool_result|AskUserQuestion","tokens":2059,"share":0.000019578233644738344},{"attr":"tool_use|TaskStop","tokens":391,"share":0.0000037144393275586347},{"attr":"tool_result|Write","tokens":108,"share":0.0000010311318189013775}],"byRequest":[{"index":1,"time":"21:16","ratio":0.052401,"inputTokens":52401,"outputTokens":268,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":2,"time":"21:16","ratio":0.064835,"inputTokens":64835,"outputTokens":1423,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":3,"time":"21:16","ratio":0.066194,"inputTokens":66194,"outputTokens":723,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":4,"time":"21:17","ratio":0.068266,"inputTokens":68266,"outputTokens":994,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":5,"time":"21:17","ratio":0.071203,"inputTokens":71203,"outputTokens":1780,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":6,"time":"21:18","ratio":0.075384,"inputTokens":75384,"outputTokens":1179,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":7,"time":"21:18","ratio":0.078999,"inputTokens":78999,"outputTokens":1646,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":8,"time":"21:18","ratio":0.080281,"inputTokens":80281,"outputTokens":1252,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":9,"time":"21:19","ratio":0.08274,"inputTokens":82740,"outputTokens":1642,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":10,"time":"21:19","ratio":0.084959,"inputTokens":84959,"outputTokens":2705,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":11,"time":"21:21","ratio":0.085684,"inputTokens":85684,"outputTokens":779,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":12,"time":"21:22","ratio":0.090563,"inputTokens":90563,"outputTokens":3437,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":13,"time":"21:22","ratio":0.098976,"inputTokens":98976,"outputTokens":472,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":14,"time":"21:23","ratio":0.106421,"inputTokens":106421,"outputTokens":5661,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":15,"time":"21:25","ratio":0.112467,"inputTokens":112467,"outputTokens":9260,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":16,"time":"21:26","ratio":0.119897,"inputTokens":119897,"outputTokens":4889,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":17,"time":"21:28","ratio":0.127669,"inputTokens":127669,"outputTokens":10430,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":18,"time":"21:30","ratio":0.136615,"inputTokens":136615,"outputTokens":7249,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":19,"time":"21:31","ratio":0.14085,"inputTokens":140850,"outputTokens":5595,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":20,"time":"21:32","ratio":0.144128,"inputTokens":144128,"outputTokens":4547,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":21,"time":"21:35","ratio":0.148518,"inputTokens":148518,"outputTokens":11404,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":22,"time":"21:37","ratio":0.152052,"inputTokens":152052,"outputTokens":13575,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":23,"time":"21:40","ratio":0.157685,"inputTokens":157685,"outputTokens":12324,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":24,"time":"21:47","ratio":0.164603,"inputTokens":164603,"outputTokens":9758,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":25,"time":"21:47","ratio":0.176974,"inputTokens":176974,"outputTokens":377,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":26,"time":"21:48","ratio":0.179232,"inputTokens":179232,"outputTokens":97,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":27,"time":"21:49","ratio":0.180058,"inputTokens":180058,"outputTokens":6419,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":28,"time":"21:49","ratio":0.189824,"inputTokens":189824,"outputTokens":386,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":29,"time":"21:49","ratio":0.192099,"inputTokens":192099,"outputTokens":1393,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":30,"time":"21:49","ratio":0.195877,"inputTokens":195877,"outputTokens":967,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":31,"time":"21:50","ratio":0.196893,"inputTokens":196893,"outputTokens":1006,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":32,"time":"21:50","ratio":0.198132,"inputTokens":198132,"outputTokens":853,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":33,"time":"21:50","ratio":0.199264,"inputTokens":199264,"outputTokens":1172,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":34,"time":"21:50","ratio":0.200715,"inputTokens":200715,"outputTokens":845,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":35,"time":"21:50","ratio":0.201793,"inputTokens":201793,"outputTokens":222,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":36,"time":"21:50","ratio":0.202053,"inputTokens":202053,"outputTokens":845,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":37,"time":"21:50","ratio":0.202993,"inputTokens":202993,"outputTokens":265,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":38,"time":"21:51","ratio":0.206807,"inputTokens":206807,"outputTokens":6466,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":39,"time":"21:51","ratio":0.213374,"inputTokens":213374,"outputTokens":1455,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":40,"time":"21:51","ratio":0.214997,"inputTokens":214997,"outputTokens":2126,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":41,"time":"21:52","ratio":0.217346,"inputTokens":217346,"outputTokens":1076,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":42,"time":"21:52","ratio":0.218755,"inputTokens":218755,"outputTokens":1834,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":43,"time":"21:52","ratio":0.220922,"inputTokens":220922,"outputTokens":1476,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":44,"time":"21:52","ratio":0.222786,"inputTokens":222786,"outputTokens":608,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":45,"time":"21:52","ratio":0.223824,"inputTokens":223824,"outputTokens":362,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":46,"time":"21:52","ratio":0.226054,"inputTokens":226054,"outputTokens":127,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":47,"time":"21:53","ratio":0.226575,"inputTokens":226575,"outputTokens":3761,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":48,"time":"21:53","ratio":0.230443,"inputTokens":230443,"outputTokens":347,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":49,"time":"21:53","ratio":0.231221,"inputTokens":231221,"outputTokens":166,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":50,"time":"21:53","ratio":0.233127,"inputTokens":233127,"outputTokens":2589,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":51,"time":"21:54","ratio":0.236586,"inputTokens":236586,"outputTokens":1719,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":52,"time":"21:54","ratio":0.238578,"inputTokens":238578,"outputTokens":1122,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":53,"time":"21:54","ratio":0.239807,"inputTokens":239807,"outputTokens":530,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":54,"time":"21:54","ratio":0.241007,"inputTokens":241007,"outputTokens":1608,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":55,"time":"21:54","ratio":0.242851,"inputTokens":242851,"outputTokens":245,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":56,"time":"21:55","ratio":0.244158,"inputTokens":244158,"outputTokens":2441,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":57,"time":"21:55","ratio":0.246947,"inputTokens":246947,"outputTokens":140,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":58,"time":"21:55","ratio":0.248732,"inputTokens":248732,"outputTokens":1571,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":59,"time":"21:55","ratio":0.250428,"inputTokens":250428,"outputTokens":2672,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":60,"time":"21:55","ratio":0.253412,"inputTokens":253412,"outputTokens":242,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":61,"time":"21:55","ratio":0.254099,"inputTokens":254099,"outputTokens":838,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":62,"time":"21:56","ratio":0.255385,"inputTokens":255385,"outputTokens":1520,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":63,"time":"21:56","ratio":0.256951,"inputTokens":256951,"outputTokens":656,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":64,"time":"21:56","ratio":0.258441,"inputTokens":258441,"outputTokens":753,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":65,"time":"21:56","ratio":0.259258,"inputTokens":259258,"outputTokens":266,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":66,"time":"21:57","ratio":0.259656,"inputTokens":259656,"outputTokens":3305,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":67,"time":"21:57","ratio":0.263271,"inputTokens":263271,"outputTokens":773,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":68,"time":"21:58","ratio":0.267826,"inputTokens":267826,"outputTokens":2563,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":69,"time":"21:58","ratio":0.270463,"inputTokens":270463,"outputTokens":2605,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":70,"time":"21:58","ratio":0.273318,"inputTokens":273318,"outputTokens":421,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":71,"time":"21:59","ratio":0.274043,"inputTokens":274043,"outputTokens":661,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":72,"time":"21:59","ratio":0.274743,"inputTokens":274743,"outputTokens":413,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":73,"time":"21:59","ratio":0.275237,"inputTokens":275237,"outputTokens":120,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":74,"time":"22:00","ratio":0.275425,"inputTokens":275425,"outputTokens":1634,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":75,"time":"22:00","ratio":0.277116,"inputTokens":277116,"outputTokens":809,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":76,"time":"22:00","ratio":0.278036,"inputTokens":278036,"outputTokens":764,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":77,"time":"22:05","ratio":0.279783,"inputTokens":279783,"outputTokens":632,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":78,"time":"22:05","ratio":0.28207,"inputTokens":282070,"outputTokens":188,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":79,"time":"22:05","ratio":0.282896,"inputTokens":282896,"outputTokens":1567,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":80,"time":"22:05","ratio":0.285857,"inputTokens":285857,"outputTokens":216,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":81,"time":"22:06","ratio":0.287523,"inputTokens":287523,"outputTokens":2432,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":82,"time":"22:06","ratio":0.290232,"inputTokens":290232,"outputTokens":168,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":83,"time":"22:06","ratio":0.291555,"inputTokens":291555,"outputTokens":540,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":84,"time":"22:06","ratio":0.293069,"inputTokens":293069,"outputTokens":1704,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":85,"time":"22:06","ratio":0.294911,"inputTokens":294911,"outputTokens":1504,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":86,"time":"22:06","ratio":0.296568,"inputTokens":296568,"outputTokens":1719,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":87,"time":"22:07","ratio":0.298804,"inputTokens":298804,"outputTokens":190,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":88,"time":"22:07","ratio":0.299584,"inputTokens":299584,"outputTokens":684,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":89,"time":"22:07","ratio":0.300679,"inputTokens":300679,"outputTokens":457,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":90,"time":"22:07","ratio":0.301252,"inputTokens":301252,"outputTokens":92,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":91,"time":"22:08","ratio":0.301697,"inputTokens":301697,"outputTokens":698,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":92,"time":"22:08","ratio":0.302561,"inputTokens":302561,"outputTokens":1343,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":93,"time":"22:22","ratio":0.325485,"inputTokens":325485,"outputTokens":454,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":94,"time":"22:22","ratio":0.32941,"inputTokens":329410,"outputTokens":499,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":95,"time":"22:24","ratio":0.329942,"inputTokens":329942,"outputTokens":2229,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":96,"time":"22:24","ratio":0.33612,"inputTokens":336120,"outputTokens":2029,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":97,"time":"22:24","ratio":0.342524,"inputTokens":342524,"outputTokens":595,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":98,"time":"22:25","ratio":0.350052,"inputTokens":350052,"outputTokens":790,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":99,"time":"22:25","ratio":0.355393,"inputTokens":355393,"outputTokens":196,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":100,"time":"22:25","ratio":0.356894,"inputTokens":356894,"outputTokens":189,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":101,"time":"22:25","ratio":0.360888,"inputTokens":360888,"outputTokens":575,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":102,"time":"22:25","ratio":0.367247,"inputTokens":367247,"outputTokens":2193,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":103,"time":"22:26","ratio":0.370881,"inputTokens":370881,"outputTokens":2303,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":104,"time":"22:26","ratio":0.373333,"inputTokens":373333,"outputTokens":245,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":105,"time":"22:26","ratio":0.37464,"inputTokens":374640,"outputTokens":870,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":106,"time":"22:27","ratio":0.377024,"inputTokens":377024,"outputTokens":2946,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":107,"time":"22:27","ratio":0.38116,"inputTokens":381160,"outputTokens":1923,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":108,"time":"22:27","ratio":0.384362,"inputTokens":384362,"outputTokens":2002,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":109,"time":"22:28","ratio":0.386496,"inputTokens":386496,"outputTokens":516,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":110,"time":"22:28","ratio":0.387098,"inputTokens":387098,"outputTokens":1881,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":111,"time":"22:29","ratio":0.389041,"inputTokens":389041,"outputTokens":1789,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":112,"time":"23:16","ratio":0.402133,"inputTokens":402133,"outputTokens":898,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":113,"time":"23:16","ratio":0.403039,"inputTokens":403039,"outputTokens":675,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":114,"time":"23:16","ratio":0.404868,"inputTokens":404868,"outputTokens":610,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":115,"time":"23:17","ratio":0.405754,"inputTokens":405754,"outputTokens":549,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":116,"time":"23:17","ratio":0.406449,"inputTokens":406449,"outputTokens":471,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":117,"time":"23:17","ratio":0.407234,"inputTokens":407234,"outputTokens":528,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":118,"time":"23:17","ratio":0.407859,"inputTokens":407859,"outputTokens":403,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":119,"time":"23:17","ratio":0.409256,"inputTokens":409256,"outputTokens":443,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":120,"time":"23:17","ratio":0.410338,"inputTokens":410338,"outputTokens":575,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":121,"time":"23:18","ratio":0.412018,"inputTokens":412018,"outputTokens":472,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":122,"time":"23:18","ratio":0.412708,"inputTokens":412708,"outputTokens":205,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":123,"time":"23:18","ratio":0.413137,"inputTokens":413137,"outputTokens":527,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":124,"time":"23:18","ratio":0.414044,"inputTokens":414044,"outputTokens":522,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":125,"time":"23:19","ratio":0.416126,"inputTokens":416126,"outputTokens":264,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":126,"time":"23:19","ratio":0.416522,"inputTokens":416522,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":127,"time":"23:20","ratio":0.416852,"inputTokens":416852,"outputTokens":656,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":128,"time":"23:22","ratio":0.417684,"inputTokens":417684,"outputTokens":233,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":129,"time":"23:22","ratio":0.418018,"inputTokens":418018,"outputTokens":46,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":130,"time":"23:22","ratio":0.418349,"inputTokens":418349,"outputTokens":1033,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":131,"time":"23:22","ratio":0.420551,"inputTokens":420551,"outputTokens":326,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":132,"time":"23:23","ratio":0.421789,"inputTokens":421789,"outputTokens":2806,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":133,"time":"23:23","ratio":0.424988,"inputTokens":424988,"outputTokens":241,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":134,"time":"23:23","ratio":0.425448,"inputTokens":425448,"outputTokens":2456,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":135,"time":"23:24","ratio":0.428749,"inputTokens":428749,"outputTokens":2405,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":136,"time":"23:24","ratio":0.433327,"inputTokens":433327,"outputTokens":2284,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":137,"time":"23:25","ratio":0.436136,"inputTokens":436136,"outputTokens":1415,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":138,"time":"23:26","ratio":0.448499,"inputTokens":448499,"outputTokens":4688,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":139,"time":"23:27","ratio":0.456193,"inputTokens":456193,"outputTokens":3179,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":140,"time":"23:27","ratio":0.4595,"inputTokens":459500,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":141,"time":"23:27","ratio":0.45983,"inputTokens":459830,"outputTokens":2723,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":142,"time":"23:27","ratio":0.463785,"inputTokens":463785,"outputTokens":198,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":143,"time":"23:28","ratio":0.465051,"inputTokens":465051,"outputTokens":3793,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":144,"time":"23:29","ratio":0.472912,"inputTokens":472912,"outputTokens":1638,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":145,"time":"23:30","ratio":0.474901,"inputTokens":474901,"outputTokens":1993,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":146,"time":"23:30","ratio":0.477101,"inputTokens":477101,"outputTokens":3962,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":147,"time":"23:31","ratio":0.481456,"inputTokens":481456,"outputTokens":3953,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":148,"time":"23:32","ratio":0.485627,"inputTokens":485627,"outputTokens":213,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":149,"time":"23:32","ratio":0.493283,"inputTokens":493283,"outputTokens":915,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":150,"time":"23:32","ratio":0.494292,"inputTokens":494292,"outputTokens":47,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":151,"time":"23:32","ratio":0.494624,"inputTokens":494624,"outputTokens":401,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":152,"time":"23:33","ratio":0.495455,"inputTokens":495455,"outputTokens":122,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":153,"time":"23:33","ratio":0.495862,"inputTokens":495862,"outputTokens":885,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":154,"time":"23:33","ratio":0.497398,"inputTokens":497398,"outputTokens":1019,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":155,"time":"23:33","ratio":0.499563,"inputTokens":499563,"outputTokens":404,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":156,"time":"23:34","ratio":0.5019,"inputTokens":501900,"outputTokens":916,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":157,"time":"23:34","ratio":0.502963,"inputTokens":502963,"outputTokens":240,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":158,"time":"23:35","ratio":0.503742,"inputTokens":503742,"outputTokens":4006,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":159,"time":"23:35","ratio":0.508117,"inputTokens":508117,"outputTokens":111,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":160,"time":"23:35","ratio":0.508513,"inputTokens":508513,"outputTokens":1431,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":161,"time":"23:35","ratio":0.512453,"inputTokens":512453,"outputTokens":1567,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":162,"time":"23:36","ratio":0.515586,"inputTokens":515586,"outputTokens":819,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":163,"time":"23:36","ratio":0.516724,"inputTokens":516724,"outputTokens":476,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":164,"time":"23:36","ratio":0.517384,"inputTokens":517384,"outputTokens":144,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":165,"time":"23:36","ratio":0.517952,"inputTokens":517952,"outputTokens":2969,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":166,"time":"23:37","ratio":0.521052,"inputTokens":521052,"outputTokens":89,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":167,"time":"23:37","ratio":0.521426,"inputTokens":521426,"outputTokens":363,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":168,"time":"23:37","ratio":0.521862,"inputTokens":521862,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":169,"time":"23:37","ratio":0.522192,"inputTokens":522192,"outputTokens":1133,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":170,"time":"23:37","ratio":0.523425,"inputTokens":523425,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":171,"time":"23:37","ratio":0.523755,"inputTokens":523755,"outputTokens":798,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":172,"time":"23:38","ratio":0.524626,"inputTokens":524626,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":173,"time":"23:38","ratio":0.524956,"inputTokens":524956,"outputTokens":206,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":174,"time":"23:38","ratio":0.525174,"inputTokens":525174,"outputTokens":46,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":175,"time":"23:38","ratio":0.525505,"inputTokens":525505,"outputTokens":549,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":176,"time":"23:38","ratio":0.526066,"inputTokens":526066,"outputTokens":46,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":177,"time":"23:39","ratio":0.526397,"inputTokens":526397,"outputTokens":2028,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":178,"time":"23:39","ratio":0.528499,"inputTokens":528499,"outputTokens":77,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":179,"time":"23:39","ratio":0.529143,"inputTokens":529143,"outputTokens":828,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":180,"time":"23:39","ratio":0.530045,"inputTokens":530045,"outputTokens":44,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":181,"time":"23:40","ratio":0.530374,"inputTokens":530374,"outputTokens":344,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":182,"time":"23:40","ratio":0.53073,"inputTokens":530730,"outputTokens":44,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":183,"time":"23:40","ratio":0.531059,"inputTokens":531059,"outputTokens":333,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":184,"time":"23:40","ratio":0.531465,"inputTokens":531465,"outputTokens":44,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":185,"time":"23:40","ratio":0.531794,"inputTokens":531794,"outputTokens":658,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":186,"time":"23:40","ratio":0.532953,"inputTokens":532953,"outputTokens":179,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":187,"time":"23:41","ratio":0.533346,"inputTokens":533346,"outputTokens":206,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":188,"time":"23:41","ratio":0.533699,"inputTokens":533699,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":189,"time":"23:41","ratio":0.534029,"inputTokens":534029,"outputTokens":533,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":190,"time":"23:41","ratio":0.534662,"inputTokens":534662,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":191,"time":"23:41","ratio":0.534992,"inputTokens":534992,"outputTokens":262,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":192,"time":"23:42","ratio":0.535676,"inputTokens":535676,"outputTokens":82,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":193,"time":"23:43","ratio":0.536043,"inputTokens":536043,"outputTokens":3945,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":194,"time":"23:43","ratio":0.540252,"inputTokens":540252,"outputTokens":1773,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":195,"time":"23:44","ratio":0.547799,"inputTokens":547799,"outputTokens":1878,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":196,"time":"23:44","ratio":0.550625,"inputTokens":550625,"outputTokens":2637,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":197,"time":"23:45","ratio":0.554803,"inputTokens":554803,"outputTokens":3308,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":198,"time":"23:46","ratio":0.558503,"inputTokens":558503,"outputTokens":249,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":199,"time":"23:46","ratio":0.558968,"inputTokens":558968,"outputTokens":393,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":200,"time":"23:46","ratio":0.559478,"inputTokens":559478,"outputTokens":357,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":201,"time":"23:48","ratio":0.559935,"inputTokens":559935,"outputTokens":135,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":202,"time":"23:48","ratio":0.560355,"inputTokens":560355,"outputTokens":313,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":203,"time":"23:48","ratio":0.560768,"inputTokens":560768,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":204,"time":"23:48","ratio":0.561098,"inputTokens":561098,"outputTokens":230,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":205,"time":"23:49","ratio":0.561428,"inputTokens":561428,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":206,"time":"23:49","ratio":0.561758,"inputTokens":561758,"outputTokens":456,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":207,"time":"23:49","ratio":0.562314,"inputTokens":562314,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":208,"time":"23:49","ratio":0.562644,"inputTokens":562644,"outputTokens":216,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":209,"time":"23:50","ratio":0.56296,"inputTokens":562960,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":210,"time":"23:50","ratio":0.56329,"inputTokens":563290,"outputTokens":1215,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":211,"time":"23:50","ratio":0.564578,"inputTokens":564578,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":212,"time":"23:50","ratio":0.564908,"inputTokens":564908,"outputTokens":385,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":213,"time":"23:50","ratio":0.565367,"inputTokens":565367,"outputTokens":80,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":214,"time":"23:51","ratio":0.565708,"inputTokens":565708,"outputTokens":448,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":215,"time":"23:51","ratio":0.566303,"inputTokens":566303,"outputTokens":46,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":216,"time":"23:51","ratio":0.566634,"inputTokens":566634,"outputTokens":872,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":217,"time":"23:51","ratio":0.567731,"inputTokens":567731,"outputTokens":91,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":218,"time":"23:51","ratio":0.568107,"inputTokens":568107,"outputTokens":1619,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":219,"time":"23:52","ratio":0.569769,"inputTokens":569769,"outputTokens":44,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":220,"time":"23:52","ratio":0.570026,"inputTokens":570026,"outputTokens":157,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":221,"time":"23:52","ratio":0.570468,"inputTokens":570468,"outputTokens":707,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":222,"time":"23:52","ratio":0.571215,"inputTokens":571215,"outputTokens":45,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":223,"time":"23:52","ratio":0.571536,"inputTokens":571536,"outputTokens":1080,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":224,"time":"23:52","ratio":0.572792,"inputTokens":572792,"outputTokens":46,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":225,"time":"23:53","ratio":0.573123,"inputTokens":573123,"outputTokens":346,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":226,"time":"23:53","ratio":0.573875,"inputTokens":573875,"outputTokens":176,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":227,"time":"23:53","ratio":0.574267,"inputTokens":574267,"outputTokens":290,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":228,"time":"23:54","ratio":0.574729,"inputTokens":574729,"outputTokens":153,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":229,"time":"23:54","ratio":0.575167,"inputTokens":575167,"outputTokens":766,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":230,"time":"23:54","ratio":0.576267,"inputTokens":576267,"outputTokens":851,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":231,"time":"23:56","ratio":0.577139,"inputTokens":577139,"outputTokens":4200,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":232,"time":"23:56","ratio":0.584047,"inputTokens":584047,"outputTokens":1656,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":233,"time":"23:58","ratio":0.586955,"inputTokens":586955,"outputTokens":897,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":234,"time":"23:59","ratio":0.588387,"inputTokens":588387,"outputTokens":4141,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":235,"time":"23:59","ratio":0.593089,"inputTokens":593089,"outputTokens":2731,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":236,"time":"00:00","ratio":0.595909,"inputTokens":595909,"outputTokens":60,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":237,"time":"00:00","ratio":0.596266,"inputTokens":596266,"outputTokens":198,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":238,"time":"00:00","ratio":0.59667,"inputTokens":596670,"outputTokens":1118,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":239,"time":"00:00","ratio":0.598053,"inputTokens":598053,"outputTokens":327,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":240,"time":"00:01","ratio":0.598764,"inputTokens":598764,"outputTokens":1431,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":241,"time":"00:01","ratio":0.604352,"inputTokens":604352,"outputTokens":2803,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":242,"time":"00:02","ratio":0.607818,"inputTokens":607818,"outputTokens":8688,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":243,"time":"00:03","ratio":0.616864,"inputTokens":616864,"outputTokens":469,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":244,"time":"00:03","ratio":0.617397,"inputTokens":617397,"outputTokens":2580,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":245,"time":"00:03","ratio":0.620415,"inputTokens":620415,"outputTokens":259,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":246,"time":"00:04","ratio":0.621176,"inputTokens":621176,"outputTokens":471,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":247,"time":"00:04","ratio":0.621711,"inputTokens":621711,"outputTokens":384,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":248,"time":"00:04","ratio":0.622142,"inputTokens":622142,"outputTokens":1337,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":249,"time":"00:06","ratio":0.623627,"inputTokens":623627,"outputTokens":5111,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":250,"time":"00:06","ratio":0.628854,"inputTokens":628854,"outputTokens":384,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":251,"time":"00:07","ratio":0.629569,"inputTokens":629569,"outputTokens":1354,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":252,"time":"00:07","ratio":0.631044,"inputTokens":631044,"outputTokens":1571,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":253,"time":"18:26","ratio":0.670402,"inputTokens":670402,"outputTokens":1009,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":254,"time":"18:26","ratio":0.671465,"inputTokens":671465,"outputTokens":208,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":255,"time":"18:26","ratio":0.67169,"inputTokens":671690,"outputTokens":1712,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":256,"time":"18:26","ratio":0.673468,"inputTokens":673468,"outputTokens":276,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":257,"time":"18:27","ratio":0.673857,"inputTokens":673857,"outputTokens":186,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":258,"time":"18:36","ratio":0.674051,"inputTokens":674051,"outputTokens":626,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":259,"time":"18:37","ratio":0.674994,"inputTokens":674994,"outputTokens":6944,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false},{"index":260,"time":"18:37","ratio":0.681991,"inputTokens":681991,"outputTokens":185,"usageSource":"transcript-tokens","credits":0,"originalCredits":0,"afterCompact":false}],"identity":{"sumAttributed":105167034,"billedInputTokens":105167034,"absDiff":0,"ok":true},"pluginVersion":"2.7.4","selfCmd":"\"/Users/zhouzhongwei/.qoder-cn/plugins/cache/qoder-marketplace/qoder-credits-inspector/2.7.4/bin/credits-inspector.sh\" cli","linkHealth":{"matched":0,"requests":260,"coverage":0,"usageSource":"transcript-tokens","breakdown":{"proxy":0,"transcriptTokens":260,"transcriptRatio":0},"logRecords":0,"lastRecordAt":null,"recentRequests":0,"proxyErrors":null,"clientAbort":null,"clientAbortMaxMs":null,"upstreamRejected":null,"aborted":null,"truncated":null,"noUsage":null,"slowestMs":null,"supersededFailure":null},"subagents":{"scanned":true,"dir":"/Users/zhouzhongwei/.qoder-cn/projects/-Users-zhouzhongwei-Desktop-ESP32-----/c24ef7f3-6001-444d-b8e7-06af8805c0c5/subagents","probedPaths":["/Users/zhouzhongwei/.qoder-cn/projects/-Users-zhouzhongwei-Desktop-ESP32-----/c24ef7f3-6001-444d-b8e7-06af8805c0c5/subagents","/Users/zhouzhongwei/.qoder-cn/projects/c24ef7f3-6001-444d-b8e7-06af8805c0c5/subagents"],"reason":"ok","count":1,"items":[{"agentId":"a5a81abbd8b6ab785","agentType":"general-purpose","description":"Security review API token guard","toolUseId":"call_73d0511405d64c04aceab679","roundTrips":31,"billedInputTokens":3026363,"peakContextRatio":0.1508,"credits":0,"originalCredits":0,"error":null}],"totals":{"roundTrips":31,"billedInputTokens":3026363,"credits":0,"originalCredits":0},"combined":{"roundTrips":291,"billedInputTokens":108193397,"credits":0,"originalCredits":0}},"manual":null,"artifacts":{"report":"report.json","canvas":"读取 md 文件，继续项目开发 附件引用： -__c24ef7f3.canvas.tsx"}} as unknown as Report;

function human(n: number): string {
  if (!isFinite(n)) return "—";
  const abs = Math.abs(n);
  if (abs >= 1e9) return (n / 1e9).toFixed(2) + "B";
  if (abs >= 1e6) return (n / 1e6).toFixed(2) + "M";
  if (abs >= 1e3) return (n / 1e3).toFixed(1) + "K";
  return String(Math.round(n));
}

function pct(x: number): string {
  return (x * 100).toFixed(1) + "%";
}

// —— 可用性口径：把 report.availability 翻成人话，并决定某个数字该显示值、「≈」还是「—」——
const AVAIL_LABEL: Record<string, string> = {
  measured: "实测",
  derived: "推导",
  fallback: "回退",
  manual: "手工",
  unavailable: "不可用",
};

const SOURCE_LABEL: Record<string, string> = {
  "desktop-rich": "桌面端富转录",
  "ide-lite": "IDE 端精简转录",
  unknown: "来源未知",
};

function availOf(av: Availability | undefined, key: keyof Availability, dflt: Avail = "measured"): Avail {
  return (av?.[key] as Avail | undefined) ?? dflt;
}

/** 段标题旁的性质标注：实测不标（默认就是实测），其余标出来。 */
function availTag(av: Availability | undefined, key: keyof Availability, dflt: Avail = "measured"): string {
  const v = availOf(av, key, dflt);
  return v === "measured" ? "" : `（${AVAIL_LABEL[v]}）`;
}

/** 不可用的量显示「—」而不是 0：IDE 端的 0 是「读不到」，不是「没发生」。 */
function orDash(
  v: number,
  av: Availability | undefined,
  key: keyof Availability,
  fmt: (n: number) => string = String
): string {
  return availOf(av, key) === "unavailable" ? "—" : fmt(v);
}

function kindLabel(kind: string): string {
  switch (kind) {
    case "read":
      return "读取";
    case "write":
      return "写入";
    case "search":
      return "搜索";
    case "shell":
      return "命令";
    default:
      return "其他";
  }
}

function shortTime(iso: string | null): string {
  if (!iso) return "—";
  const d = new Date(iso);
  if (isNaN(d.getTime())) return String(iso);
  const p = (v: number) => String(v).padStart(2, "0");
  return `${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`;
}

export default function SessionTokensReport() {
  if (!REPORT) {
    return (
      <ReportShell width="wide" ariaLabel="会话 token 消耗截析">
        <Stack gap="component">
          <H1>会话 token 消耗截析</H1>
          <Text tone="secondary">报告数据尚未注入。请在会话中触发一次 Stop 钩子，或运行 CLI 生成 report.json。</Text>
        </Stack>
      </ReportShell>
    );
  }

  const r = REPORT;
  const s = r.session;
  const c = r.context;
  const t = r.totals;
  const av = r.availability;
  const manual = r.manual ?? null;
  const sourceLabel = SOURCE_LABEL[r.source ?? "unknown"] ?? "来源未知";
  // 有没有 usage 决定整份报告是「真值/推导」还是「一律 —」。手工回填的 credits 不算有 usage，
  // 否则下面按 ratio 推导的图表会照画一堆 0。
  const hasUsage = availOf(av, "roundTrips") === "measured";
  const manualCredits = manual?.credits ?? null;

  // 报告里出现的命令一律用数据层注入的插件入口（Windows 上是自带启动器的绝对路径，免装 Node）。
  // 旧报告没有这个字段时回退原写法，不比改动前更差。
  const CLI = r.selfCmd || "node scripts/cli.mjs";

  // credits 覆盖范围：credits 与「计费输入总量」并排放在头部，读者一除就得到单价。
  // 混合会话里 credits 只来自转录路径的那几笔（实测某会话 413 笔里只有 1 笔带 credits），
  // 部分覆盖不说出来 = 把局部真值当全量展示。
  const cov = r.creditsCoverage ?? null;
  const covPartial = !!(cov && !cov.full && cov.roundTrips > 0);
  const covNote = covPartial ? ` · 仅覆盖 ${cov!.trips}/${cov!.roundTrips} 笔往返（占计费输入 ${pct(cov!.tokenShare)}）` : "";

  // 缓存命中：代理记录里一直带着 cachedTokens，此前采集了却从不呈现。
  const cachedMeasured = availOf(av, "cachedTokens") === "measured";
  const cachedText = cachedMeasured
    ? `输入 ${human(t.billedInputTokens)}，其中缓存命中 ${human(t.cachedTokens ?? 0)}（${pct(t.cachedShare ?? 0)}，${t.cachedTrips ?? 0} 笔往返带缓存）——供应商对重复叠加的前缀打折，故按 token 数的节省大于按计费的节省。`
    : "";

  // 代理告警只在「失败记录仍然成立」时才报：status.json 只写不清，陈旧失败会把用户推去改
  // 本来正确的 Base URL，越修越坏；而同一份报告里的 lastRecordAt / matched 是它在跑的硬证据。
  const proxyAlarm = r.proxy?.status && !r.proxy.statusSuperseded ? r.proxy.status : null;
  const proxyAlive = !proxyAlarm && (r.proxy?.logRecords ?? 0) > 0;

  // 官方 UI 一场会话扣费 = 主链 + 子代理，故有子代理时 headline 必须给 combined，否则比 UI 少一截
  const creditScope =
    r.subagents && r.subagents.count > 0
      ? {
          credits: r.subagents.combined.credits,
          note: `主链 ${t.credits} + 子代理 ${r.subagents.totals.credits} · 原始 ${r.subagents.combined.originalCredits}`,
        }
      : { credits: t.credits, note: `原始 ${t.originalCredits}（实测）` };

  const headline: MetricItem[] = [
    {
      label: "计费输入总量",
      value: hasUsage ? human(t.billedInputTokens) : "—",
      description: hasUsage
        ? availOf(av, "tokens") === "measured"
          ? `Σ prompt_tokens（实测真值）${covPartial ? ` · 覆盖全部 ${cov!.roundTrips} 笔往返` : ""}`
          : `Σ 上下文 × 往返${availTag(av, "tokens", "derived")}${covPartial ? ` · 覆盖全部 ${cov!.roundTrips} 笔往返` : ""}`
        : "转录无 usage",
    },
    {
      label: "当前上下文",
      value: hasUsage ? human(t.netContextTokens) : "—",
      description: hasUsage
        ? `峰值 ${pct(c.peakContextRatio)}${s.compactions ? "（压缩后起算）" : ""}`
        : "转录无 usage",
    },
    {
      label: "重发放大",
      value: hasUsage ? `${t.amplification}×` : "—",
      description: `往返 ${hasUsage ? `${s.roundTrips} 次` : "—"}`,
    },
    {
      label: "Credits",
      // 代理路径（自定义模型）token 是实测真值但 credits 无来源：hasUsage 为真也要显示「—」，
      // 否则 t.credits=0 会被读成「这次没花钱」。
      value:
        manualCredits != null
          ? `${manualCredits}`
          : hasUsage && availOf(av, "credits") !== "unavailable"
            ? `${creditScope.credits}`
            : "—",
      description:
        manualCredits != null
          ? `官方 UI 手工录入 · 本地 ${creditScope.credits}`
          : hasUsage && availOf(av, "credits") !== "unavailable"
            ? `${creditScope.note}${covNote}`
            : r.usageSource === "proxy" || r.usageSource === "transcript-tokens" || r.usageSource === "mixed"
              ? "自定义模型（BYOK）不经 Qoder 计费网关，无 credits 真值"
              : hasUsage
                ? "转录带 usage 但没有 credits 字段，本地无计费真值"
                : "本地不可用，见下方告警",
    },
  ];

  const pieData = r.byCategory.map((x) => ({ label: x.label, value: x.tokens }));

  // 系统提示词是报告里少数「用户能直接动」的一项：它每轮被完整重发，总量 = 每请求规模 × 往返数，
  // 而它的大小由装了多少插件与技能决定。占比小时不必啰嗦。
  const sysCat = r.byCategory.find((x) => x.key === "system");
  const sysNote =
    hasUsage && sysCat && sysCat.share >= 0.1
      ? ` 系统提示词占 ${pct(sysCat.share)}（${human(c.systemPromptTokens)}/请求 × ${s.roundTrips} 次往返 = ${human(sysCat.tokens)}）：它每轮都被完整重发，大小由你装了多少插件与技能决定，精简技能能直接压低这一项——本插件自己的技能描述也常驻在里面（约 170 token）。`
      : "";

  const tools = r.byTool.slice(0, 8);
  const toolCategories = tools.map((x) => x.tool);
  const toolSeries = [{ name: "重发 tokens", data: tools.map((x) => x.tokens) }];
  // 「单次」= 平均每次调用带来的重发 token。总量榜会埋掉次数少但每次极贵的工具：
  // 实测 Read 只 29 次却吃 335 万，单次是 Edit 的 2.6 倍。
  const toolRows = tools.map((x) => [
    x.tool,
    human(x.tokens),
    pct(x.share),
    String(x.calls),
    x.perCall == null ? "—" : human(x.perCall),
  ]);

  const files = r.byFile.slice(0, 20);
  const fileRows = files.map((f) => [
    f.label,
    kindLabel(f.kind),
    human(f.billed),
    pct(f.share),
    f.perRead == null ? "—" : human(f.perRead),
    String(f.trips),
    String(f.reads),
  ]);

  const byReq = r.byRequest ?? [];
  const reqLabels = byReq.map((x, i) => x.time || `#${x.index ?? i + 1}`);
  const reqInputs = byReq.map((x) => x.inputTokens);
  const reqCredits = byReq.map((x) => x.credits);
  // credits 只在覆盖全部往返时才画曲线：部分覆盖（BYOK 混合会话实测 413 笔里 1 笔有 credits）
  // 画出来是一地零，既读不出形状，还会暗示「其余往返没花钱」。
  const showCreditsChart = hasUsage && !covPartial && availOf(av, "credits") !== "unavailable";

  // 按类别下钻：类别小计行（accent/neutral）+ 其工具/文件明细行（default），用 rowTone 分组着色。
  const catDetail = r.byCategoryDetail ?? [];
  const detailRows: string[][] = [];
  const detailTones: ("accent" | "neutral" | "default")[] = [];
  for (const cc of catDetail) {
    const hasKids = cc.children.length > 0;
    detailRows.push([cc.label, "—", hasKids ? "小计" : "（整体，无工具/文件归属）", human(cc.tokens), pct(cc.share), "100%", "—"]);
    detailTones.push(hasKids ? "accent" : "neutral");
    for (const k of cc.children) {
      detailRows.push(["", k.tool || "—", k.label, human(k.tokens), pct(k.share), pct(k.catShare), String(k.trips)]);
      detailTones.push("default");
    }
  }

  // 子代理账：Agent 派发的子代理消耗不在主链里，单独一段呈现（无子代理则整段不渲染）。
  const sub = r.subagents;
  const subItems = sub?.items ?? [];
  const subRows: string[][] = [];
  const subTones: ("accent" | "default")[] = [];
  for (const a of subItems) {
    subRows.push([
      a.description || a.agentId,
      a.agentType || "—",
      String(a.roundTrips),
      human(a.billedInputTokens),
      pct(a.peakContextRatio),
      String(a.credits),
      String(a.originalCredits),
      a.error || "—",
    ]);
    subTones.push("default");
  }
  if (sub && subItems.length > 0) {
    subRows.push([
      "合计（主链 + 子代理）",
      "—",
      String(sub.combined.roundTrips),
      human(sub.combined.billedInputTokens),
      "—",
      String(sub.combined.credits),
      String(sub.combined.originalCredits),
      `主链 ${t.credits} / 子代理 ${sub.totals.credits}`,
    ]);
    subTones.push("accent");
  }

  // 压缩单笔成本：输入/摘要一律取数据层归一后的生效值（有代理实测就是实测，否则是客户端自估），
  // 并用「口径」列把两者分开——混着显示会让自估值被当成实测。
  const ccost = r.compactionCost;
  const ccItems = ccost?.items ?? [];
  const compactRows: string[][] = ccItems.map((e) => [
    `#${e.index}`,
    shortTime(e.at),
    e.trigger || "—",
    e.effectiveInputTokens == null ? "—" : human(e.effectiveInputTokens),
    e.effectiveOutputTokens == null ? "—" : human(e.effectiveOutputTokens),
    e.nextInputTokens == null ? "—" : human(e.nextInputTokens),
    e.savedTokens == null ? "—" : human(e.savedTokens),
    e.proxy && e.proxy.ms != null ? `${Math.round(e.proxy.ms / 1000)}s` : "—",
    e.proxy ? "实测" : "自估",
  ]);

  // IDE 端仅剩的真值：工具调用次数与文件读取次数（不依赖 usage，两种转录都写 tool_use 块）。
  const residueRows: string[][] = [];
  if (!hasUsage) {
    for (const x of r.byTool.filter((v) => v.calls > 0).sort((a, b) => b.calls - a.calls).slice(0, 15)) {
      residueRows.push([x.tool, "工具", String(x.calls), "—", "—"]);
    }
    for (const f of r.byFile.filter((v) => v.reads > 0).sort((a, b) => b.reads - a.reads).slice(0, 15)) {
      residueRows.push([f.label, kindLabel(f.kind), "—", String(f.reads), String(f.trips)]);
    }
  }

  // A1 三值：一次带 usage 的往返都没有时 0 <= max(2,0) 恒成立，会把「没数据」判成「校验通过」，
  // 故 breakdown.mjs 在 reqCount===0 时给 null；这里必须显示「不适用」而不是绿色通过。
  const identityText =
    r.identity.ok == null
      ? "恒等式 A1 不适用（本转录没有一次带 usage 的往返）。"
      : r.identity.ok
        ? `归因覆盖 ${pct(t.coverage)}${availTag(av, "categoryShare", "derived")}，恒等式 A1 通过（|Δ|=${r.identity.absDiff}）。`
        : `归因覆盖 ${pct(t.coverage)}，恒等式 A1 未通过（|Δ|=${r.identity.absDiff}）。`;
  // 窗口读不到时是静默回退的 200000，而所有 token 数字都乘它 —— 必须显式标 ≈ 与来源。
  const cwIsFallback = availOf(av, "contextWindow") === "fallback";
  const cwText = cwIsFallback ? `≈${human(c.contextWindow)}（回退值）` : human(c.contextWindow);
  // 当前占用头条：以最新上下文（currentContextTokens）为准；段内单调递增 ⇒ 旧版峰值与当前恒等，故合并为一条。
  const curCtx = c.currentContextTokens ?? c.peakContextTokens;
  const netAdv = c.netUserAdvice || c.peakUserAdvice || c.peakAdvice || null;
  const limitSrcLabel =
    c.userContextLimitSource === "manual" ? "手工"
    : c.userContextLimitSource === "config" ? "配置"
    : c.userContextLimitSource === "derived" ? "实测反推"
    : "默认";
  // 阈值来源非 manual/config/derived ⇒ 用的是内置兜底 200K，不是用户在 Qoder 设的真值，需显式提示如何改。
  const limitIsDefault = c.userContextLimitSource !== "manual" && c.userContextLimitSource !== "config" && c.userContextLimitSource !== "derived";
  // 上下文对比表：把旧版挤成一段小字的「界面显示 / 自动压缩实况 / 历史高点」拆成可扫读的行，无数据不占位。
  const ctxRows: string[][] = [];
  if (c.userContextLimit != null && Number.isFinite(c.contextWindow)) {
    ctxRows.push(
      c.contextWindow > c.userContextLimit
        ? ["Qoder 界面进度条", pct(c.netWindowRatio ?? c.peakContextRatio), `按模型物理窗口 ${cwText} 算，比你真实占比低约 ${(c.contextWindow / c.userContextLimit).toFixed(1)} 倍——界面显得偏空、有迷惑性，别信它`]
        : ["Qoder 界面进度条", pct(c.netWindowRatio ?? c.peakContextRatio), `按模型窗口 ${cwText} 算，与你实设上限一致，显示无偏差`],
    );
  }
  if (c.observedAutoCompactions != null && c.observedAutoCompactions > 0 && c.observedAutoTriggerTokens != null) {
    ctxRows.push(["自动压缩实况", `自动 ${c.observedAutoCompactions} 次`, `触发点在 ~${human(c.observedAutoTriggerTokens)}（窗口的 ${pct(c.autoTriggerRatio ?? 0)}）`]);
  } else if (s.compactions > 0) {
    ctxRows.push(["压缩实况", `手动 ${s.compactions} 次`, "本场未见自动压缩，均为你手动触发"]);
  }
  if (c.peakSessionNotable) {
    ctxRows.push(["压缩前历史高点", `${pct(c.peakSessionRatio ?? 0)}（${human(c.peakSessionTokens ?? 0)}）`, "本场曾达到的最高占用"]);
  }

  // 链路健康度：把 --request-log 的逐笔归因压成一行结论（明细属于排障，留在 CLI）。
  // 分两档：本会话确实走在代理链路上（proxy/mixed）才印「最近 N 笔」的失败统计与排障命令；
  // token 全来自转录的会话里，那些统计说的是别的会话，印成 warning + 命令是噪音，只留覆盖率与最近记录时间。
  // 纯官方模型用户从没配过代理，整行不渲染。
  const lhRaw = r.linkHealth ?? null;
  const lh = lhRaw && (r.proxy?.configured || lhRaw.matched > 0) ? lhRaw : null;
  const lhOnPath = !!lh && (lh.matched > 0 || lh.usageSource === "proxy" || lh.usageSource === "mixed");
  const lhErrors = lh ? lh.proxyErrors ?? 0 : 0;
  const lhBad = lhOnPath && lhErrors > 0;
  const lhTone: "info" | "warning" = lhBad ? "warning" : "info";
  // 三档拆分一行说清：代理实测 / 转录 input_tokens / 转录 ratio×window 各多少笔。
  // 旧报告（v3）无 breakdown 字段时退回到只报 matched。
  const lhBd = lh?.breakdown ?? null;
  const lhBdText = lhBd
    ? `拆分：代理 ${lhBd.proxy} 笔 · 转录 input_tokens ${lhBd.transcriptTokens} 笔 · 转录 ratio×窗口 ${lhBd.transcriptRatio} 笔`
    : "";
  const lhSrcNote = !lh
    ? ""
    : lh.usageSource === "proxy"
      ? "：全部为供应商实测"
      : lh.usageSource === "transcript-tokens"
        ? "：本会话 token 全来自转录 input_tokens（BYOK，代理未在链路上）"
        : lh.usageSource === "transcript-ratio"
          ? "：本会话 token 由 ratio×窗口推导（官方模型）"
          : lh.usageSource === "mixed"
            ? "：多源混合，以下拆分列为准"
            : lh.usageSource === "transcript"
              ? "：本会话 token 全部来自转录，代理不在链路上"
              : "";
  const lhText = !lh
    ? ""
    : [
        lh.requests > 0
          ? `代理覆盖 ${lh.matched}/${lh.requests} 笔往返（${pct(lh.coverage)}）${lhSrcNote}`
          : "本会话没有带 usage 的往返，代理无从覆盖",
        lhBdText,
        lh.lastRecordAt ? `代理最近记录 ${shortTime(lh.lastRecordAt)}` : proxyAlive ? "代理有记录但无时间戳" : "代理从未记到流量",
        lhOnPath && lh.recentRequests
          ? `最近 ${lh.recentRequests} 笔：代理失败 ${lh.proxyErrors} · 上游报错 ${lh.upstreamRejected} · 客户端提前断开 ${lh.aborted} · 成功但无 usage ${lh.noUsage}${
              lh.slowestMs != null ? ` · 最慢 ${Math.round(lh.slowestMs / 1000)}s` : ""
            }`
          : lhOnPath
            ? "请求诊断日志为空（运行中的代理是旧版，或还没记到）"
            : "",
        lhBad ? `有「代理失败」= 请求没出得去或代理自己抛了，跑 ${CLI} --request-log 看归因` : "",
        !lhOnPath && lhErrors > 0 ? `代理另有 ${lhErrors} 笔失败，属于走代理的那些会话` : "",
        lh.supersededFailure
          ? `${shortTime(lh.supersededFailure.at ?? null)} 那条「拉起失败（${lh.supersededFailure.error}）」已被之后的流量推翻，无需处理`
          : "",
      ]
        .filter(Boolean)
        .join("。") + "。";

  return (
    <ReportShell width="wide" ariaLabel="会话 token 消耗截析">
      <Stack gap="sectionCompact">
        <header>
          <Stack gap="component">
            <H1>会话 token 消耗截析</H1>
            <Text tone="secondary">
              {s.model || "未知模型"}
              {s.modelSource === "manual" ? "（手工录入）" : ""} · {sourceLabel} · 会话{" "}
              {String(s.id || "").slice(0, 8)}
              {s.title ? `「${s.title}」` : ""} · {shortTime(s.startedAt)} →{" "}
              {shortTime(s.endedAt)} · 压缩{" "}
              {availOf(av, "compactions") === "unavailable" ? "—" : `${s.compactions} 次`}
              {r.usageSource ? ` · usage 来源 ${
                r.usageSource === "proxy"
                  ? "代理实测"
                  : r.usageSource === "transcript-tokens"
                    ? "转录 input_tokens"
                    : r.usageSource === "transcript-ratio"
                      ? "转录 ratio×窗口"
                      : r.usageSource === "mixed"
                        ? "多源混合"
                        : "转录"
              }` : ""}
              {r.pluginVersion ? ` · v${r.pluginVersion}` : ""} · schema v{r.schemaVersion}
            </Text>
            <MetricsGrid variant="header" columns={4} items={headline} />
          </Stack>
        </header>

        {!hasUsage && r.source === "desktop-rich" && (
          <Callout tone="danger" title="本报告数值不可用：自定义模型（BYOK）不经 Qoder 计费网关">
            转录是桌面端富布局，但 assistant entry 里没有 message.usage——自定义模型（如千问
            tokenplan）的响应不经 Qoder 计费网关，credits / context_usage_ratio 无来源，提供商返回的
            usage 客户端也不落盘（已实测扫过 ~/.qoder-cn、~/.qoder、~/.qoder-cli 与 %APPDATA%\QoderCN）。
            本地补救（改一个配置文件即可，免装 Node、之后全自动）：编辑 {"`~/.qoder-credits-proxy/config.json`"}，
            把 {"`upstream`"} 填成你的供应商根地址（= Base URL 去掉结尾 /v1），再把自定义模型 Base URL 的 host:port
            换成 {`127.0.0.1:${r.proxy?.port ?? 49787}`}（路径保留），新开一个会话即自动拉起代理、按 message.id
            精确 join 出实测 token（credits 仍无真值）。装了 Node 也可用 {"`--setup-proxy`"} / {"`--check-proxy`"} 一步到位。
            手工回填通道同样可用：
            {"`.qoder-credits/overrides/<sessionId>.json`"}。
          </Callout>
        )}

        {!hasUsage && r.source !== "desktop-rich" && (
          <Callout tone="danger" title="本报告数值不可用：转录不含 message.usage">
            这是 {sourceLabel}（IDE 端客户端）。它的转录只写 session_meta / user / assistant / progress 四种 entry，
            message.usage 整个字段不存在，也不落到本地任何其它文件（已实测扫过 ~/.qoder-cn、~/.qoder、
            ~/.qoder-cli 与 %APPDATA%\QoderCN）。因此 Credits、token 与各类占比一律显示「—」而不是 0 ——
            0 会被误读成「这次没花钱」。真值只有官方 UI 有：把它填进{" "}
            {"`.qoder-credits/overrides/<sessionId>.json`"} 后重跑，上方会出现「官方 UI 真值」一段并与本地并列对账。
          </Callout>
        )}

        {manual && (
          <Callout tone="success" title="官方 UI 真值（手工录入，未覆盖任何本地数字）">
            Credits {manual.credits ?? "—"} · 原价 {manual.originalCredits ?? "—"}
            {manual.model ? ` · 模型 ${manual.model}` : ""}
            {manual.durationMin != null ? ` · 时长 ${manual.durationMin} min` : ""}
            {manual.startedAt ? ` · ${shortTime(manual.startedAt)}` : ""}
            {manual.localCoverage != null
              ? ` · 本地${manual.localScope === "combined" ? "合计（主链+子代理）" : "主链"} ${manual.localCredits ?? t.credits}，覆盖 ${pct(manual.localCoverage)}`
              : " · 本地无 usage，无法对账"}
            {manual.note ? `。备注：${manual.note}` : ""}
          </Callout>
        )}

        {sub && sub.count === 0 && sub.reason && sub.reason !== "no-dir" && (
          <Callout tone="warning" title={`子代理账未汇总（${sub.reason}）`}>
            探测过的候选目录：{(sub.probedPaths ?? []).join("  |  ") || "（无）"}
          </Callout>
        )}

        {proxyAlarm && (
          <Callout tone="warning" title={`代理自动启动失败（${proxyAlarm.error}）`}>
            {proxyAlarm.error === "EADDRINUSE"
              ? `端口 ${proxyAlarm.port ?? "—"} 被占用，自定义模型将无法对话。请换一个空闲端口重启代理：${CLI} --setup-proxy --port <新端口>，并把模型 Base URL 改成新端口。`
              : `代理未就绪（${proxyAlarm.error}），自定义模型可能无法对话。请运行 ${CLI} --check-proxy 查看链路状态。`}
          </Callout>
        )}

        {r.proxy?.dormant && !proxyAlarm && (
          <Callout tone="info" title="代理长期空闲">
            代理已配置但超过 14 天没有记录到流量（可能你已改回官方模型）。如不再使用自定义模型，可运行{" "}
            {CLI} --stop-proxy 停用代理；保留也不影响官方模型。
          </Callout>
        )}

        {cwIsFallback && (
          <Callout tone="warning" title="上下文窗口为回退值 200K（未从 runtime-config / usage 反推 / ManualTruth 拿到真值）">
            本会话所有以窗口为分母的占比与「峰值建议」都可能偏大，而绝对 token 数（已改以 S 真值为底）不受影响。
            建议在 {"`.qoder-credits/overrides/<sessionId>.json`"} 里手工填 {"`contextWindow`"}（如 qwen3-max=1000000），或等一笔带 input_tokens+ratio 的往返写入转录后自动反推生效。
          </Callout>
        )}

        {hasUsage && netAdv && c.userContextLimit != null && (
          <Stack gap="component">
            <Callout
              tone={netAdv.tone}
              title={`你真实的上下文占用 ${pct(c.netUserRatio ?? c.peakUserRatio ?? 0)}（${human(curCtx)} / 阈值 ${human(c.userContextLimit)}・${limitSrcLabel}）`}
            >
              {netAdv.text}
              {limitIsDefault && (
                <Text tone="secondary">
                  {` ⚙ 这里的 ${human(c.userContextLimit)} 是插件内置默认值，不是你在 Qoder「模型管理」里设的真实上限（插件读不到那个设置）。想按真实阈值算：在 ~/.qoder-credits-proxy/config.json 填 "userContextLimit": <你的上限>（对所有会话生效），或对本会话在 .qoder-credits/overrides/<会话id>.json 填同名字段，重跑报告即生效。`}
                </Text>
              )}
            </Callout>
            {ctxRows.length > 0 && (
              <Table
                headers={["对比口径", "数值", "说明"]}
                rows={ctxRows}
                density="compact"
              />
            )}
          </Stack>
        )}

        {c.thresholdNotEnforced && (
          <Callout tone="warning" title="⚠ 自动压缩不会在你设的阈值触发（本条最重要）">
            你的模型物理窗口是 {cwText}，Qoder 的自动压缩要等上下文涨到窗口 ~85%（≈{human(Math.round(c.contextWindow * 0.85))}）才触发；
            你在模型管理里设的 {human(c.userContextLimit)} 上限远在其下，永远不会触发自动压缩。
            请照上面「你真实的上下文占用」那条，到点自己手动压缩，别等它自动压。
          </Callout>
        )}

        {lh && (
          <Callout tone={lhTone} title="链路健康度">
            {lhText}
          </Callout>
        )}

        <Callout tone="info" title="度量口径">
          计费输入总量逐笔锁定真值（优先级：代理 promptTokens &gt; 转录 usage.input_tokens &gt; ratio{availTag(av, "contextRatio")} × {cwText}
          {cwIsFallback ? "，未拿到真窗口、全部 token 数字随之带 ≈" : ""}）；各类别/文件按块估算规模比例分摊
          {availTag(av, "categoryShare", "derived")}。{identityText}
          {cachedText ? ` ${cachedText}` : ""}
          {covPartial
            ? ` Credits 只来自 ${cov!.trips}/${cov!.roundTrips} 笔往返（占计费输入 ${pct(cov!.tokenShare)}），其余往返走代理实测、不经 Qoder 计费，故不要拿 Credits 去除以计费输入总量算单价。`
            : ""}
        </Callout>

        {byReq.length > 0 && (
          <ReportSection
            title="逐请求明细（每一次往返）"
            description={
              showCreditsChart
                ? "每个 round-trip 的真实输入规模与 credits；曲线骤降处为上下文压缩重置（顶部四项为会话累计，此处为每一次）"
                : `每个 round-trip 的真实输入规模；曲线骤降处为上下文压缩重置。credits 曲线未画：本会话只有 ${cov?.trips ?? 0}/${cov?.roundTrips ?? byReq.length} 笔往返带 credits（其余走代理实测、不经 Qoder 计费），画出来是一地零。`
            }
            meta={`${byReq.length} 次往返 · 压缩 ${orDash(s.compactions, av, "compactions")} 次`}
            divided
          >
            {showCreditsChart ? (
              <ChartComparisonGrid>
                <ChartContainer title="每次输入 tokens" ariaLabel="每次输入 tokens">
                  <LineChart
                    categories={reqLabels}
                    series={[{ name: "输入 tokens", data: reqInputs, tone: "info" }]}
                    height={220}
                    valueFormatter={human}
                    ariaLabel="每次请求输入 tokens"
                  />
                </ChartContainer>
                <ChartContainer title="每次 credits" ariaLabel="每次 credits">
                  <LineChart
                    categories={reqLabels}
                    series={[{ name: "credits", data: reqCredits, tone: "warning" }]}
                    height={220}
                    ariaLabel="每次请求 credits"
                  />
                </ChartContainer>
              </ChartComparisonGrid>
            ) : (
              <ChartContainer title="每次输入 tokens" ariaLabel="每次输入 tokens">
                <LineChart
                  categories={reqLabels}
                  series={[{ name: "输入 tokens", data: reqInputs, tone: "info" }]}
                  height={220}
                  valueFormatter={human}
                  ariaLabel="每次请求输入 tokens"
                />
              </ChartContainer>
            )}
          </ReportSection>
        )}

        {hasUsage && ccItems.length > 0 && (
          <ReportSection
            title="压缩单笔成本（会话里最贵的那几笔调用）"
            description="每次压缩本身就是一笔普通模型调用：整份上下文当 prompt 进去、摘要当 completion 出来。此前报告只显示「压缩 N 次」，把单笔最贵的开销藏成了一个计数。「省下」= 压缩前规模 − 压缩后首轮实测输入（地板）。口径列：实测=能在代理日志里唯一对上的供应商真值；自估=客户端在压缩边界里写的前后规模。"
            meta={`${ccItems.length} 次 · 输入累计 ${human(ccost?.totals.preTokens ?? 0)} · 摘要累计 ${human(ccost?.totals.postTokens ?? 0)} · 累计省下 ${human(ccost?.totals.savedTokens ?? 0)} · 其中 ${ccost?.totals.measured ?? 0} 笔为供应商实测`}
            divided
          >
            <Table
              headers={["第几次", "时刻", "触发", "输入", "摘要输出", "压缩后首轮", "省下", "耗时", "口径"]}
              rows={compactRows}
              density="compact"
              stickyHeader
            />
          </ReportSection>
        )}

        {sub && subItems.length > 0 && (
          <ReportSection
            title="子代理账（Agent 派发）"
            description="子代理的每次往返只写进它自己的独立转录，不计入上方主链任何数字；官方 UI 的一场会话扣费 = 主链 + 各子代理。"
            meta={`${subItems.length} 个子代理 · 主链 ${t.credits} + 子代理 ${sub.totals.credits} = 合计 ${sub.combined.credits} Credits`}
            divided
          >
            <Table
              headers={["子代理", "类型", "往返", "计费输入", "峰值占比", "Credits", "原价", "备注"]}
              rows={subRows}
              rowTone={subTones}
              density="compact"
              stickyHeader
            />
          </ReportSection>
        )}

        {hasUsage && r.byCategory.length > 0 && (
          <ReportSection
            title="按类别占比"
            description={`会话计费输入 token 在各来源间的分布（完整划分，占比之和 = 100%）${sysNote}`}
            meta={human(t.billedInputTokens) + ` tokens${availTag(av, "categoryShare", "derived")}`}
            divided
          >
            <ChartContainer ariaLabel="按类别占比">
              <PieChart donut data={pieData} centerLabel="计费输入" valueFormatter={human} />
            </ChartContainer>
          </ReportSection>
        )}

        {hasUsage && catDetail.length > 0 && (
          <ReportSection
            title="按类别下钻（工具 / 文件路径）"
            description="每个类别的消耗再拆到工具与具体文件/路径：工具返回、工具调用可精确到路径，其余类别为整体（无文件归属）。数值均为重发计费 token。"
            meta={`占总额=占计费输入总量 · 占本类=占该类别 · 程数=存活往返累计${availTag(av, "fileShare", "derived")}`}
            divided
          >
            <Table
              headers={["类别", "工具", "文件 / 路径", "重发 tokens", "占总额", "占本类", "程数"]}
              rows={detailRows}
              rowTone={detailTones}
              density="compact"
              stickyHeader
            />
          </ReportSection>
        )}

        {hasUsage && tools.length > 0 && (
          <ReportSection
            title="按工具占比"
            description="各工具相关内容（调用参数 + 返回）重发累计的计费 token 占比（仅工具相关块，非完整划分，占比之和 < 100%）。「单次」= 平均每次调用带来的重发 token：总量榜会把「次数少但每次极贵」的工具埋掉，这一列专门把它捞出来。"
            meta={`token 占比${availTag(av, "toolShare", "derived")} · 调用次数为实测`}
            divided
          >
            <Stack gap="component">
              <ChartContainer ariaLabel="按工具占比">
                <BarChart horizontal categories={toolCategories} series={toolSeries} valueFormatter={human} ariaLabel="按工具占比" />
              </ChartContainer>
              <Table
                headers={["工具", "重发 tokens", "占比", "调用", "单次"]}
                rows={toolRows}
                density="compact"
                stickyHeader
              />
            </Stack>
          </ReportSection>
        )}

        {hasUsage && fileRows.length > 0 && (
          <ReportSection
            title="按文件占比"
            description="精确到路径/文件名：内容随上下文被重复发送累计的计费 token 占比（Top 20，仅可归因文件的块）。「单次读取」= 这个文件平均每次被读取最终烧掉多少（含此后每一程的重发）——读一次就烧掉十几万的文件，在按总量排序的榜上毫不起眼。"
            meta={`程数=存活往返累计 · 读取=返回次数（实测）${availTag(av, "fileShare", "derived")}`}
            divided
          >
            <Table
              headers={["文件", "种类", "重发 tokens", "占比", "单次读取", "程数", "读取"]}
              rows={fileRows}
              density="compact"
              stickyHeader
            />
          </ReportSection>
        )}

        {!hasUsage && residueRows.length > 0 && (
          <ReportSection
            title="工具调用与文件读取（计数为实测）"
            description="占比与 token 一律不可用，但 tool_use 块两种转录都写，所以「谁被调了几次、谁被读了几次」仍是真值 —— IDE 端不是一无所有。"
            meta={`${t.toolCalls ?? 0} 次工具调用${availTag(av, "toolCalls")} · ${t.fileReads ?? 0} 次文件读取${availTag(av, "fileReads")} · ${s.turns} 轮对话`}
            divided
          >
            <Table
              headers={["工具 / 文件", "种类", "调用", "读取", "程数"]}
              rows={residueRows}
              density="compact"
              stickyHeader
            />
          </ReportSection>
        )}
      </Stack>
    </ReportShell>
  );
}
