'use strict';

const $ = id => document.getElementById(id);
const source = $('source');
const gutter = $('gutter-lines');
const tabs = Array.from(document.querySelectorAll('.masthead [role="tab"]'));
const editorTabs = Array.from($('editor-tabs').querySelectorAll('[role="tab"]'));
const editorModes = {
  c: { label: 'C 源代码', hint: '编译并装载后，可在反汇编视图中设置断点。', load: '编译并装载' },
  asm: { label: '手写汇编', hint: '点击行号设置或取消断点。', load: '汇编并装载' },
  disassembly: { label: '反汇编', hint: '地址 · 机器码 · 指令。函数标签单独显示，点击指令行的行号可设置断点。' },
};
const latchBlocks = Array.from(document.querySelectorAll('[data-latch]'));
const stageColumns = Array.from(document.querySelectorAll('.stage-summary > li'), column => ({
  column, instruction: column.querySelector('.stage-instruction'), detail: column.querySelector('.stage-detail'),
}));
const pageSize = 32;
const executionActions = { step: '执行单步', multi: '执行多步', auto: '开始自动运行' };
const predictors = { 'not-taken': '静态：不跳转', taken: '静态：跳转', bht: '两位动态预测（BHT）' };
const metricFields = [
  ['cycles', '总周期数'], ['retired', '已提交指令数'], ['cpi', 'CPI'],
  ['dataStalls', '数据冒险停顿周期'], ['controlFlushes', '控制冒险冲刷周期'],
  ['predictionAccuracy', '分支预测准确率（%）'],
];
const latchFields = [
  ['id', '指令 ID', 'number'], ['line', '源行号', 'number'],
  ['pc', 'PC'], ['word', '机器码'], ['mnemonic', '助记符', 'text'],
  ['width', '指令字节数', 'number'],
  ['predictedPC', '预测 PC'], ['actualPC', '实际 PC'],
  ['rs1', 'rs1', 'number'], ['rs2', 'rs2', 'number'], ['rd', 'rd', 'number'], ['imm', '立即数'],
  ['opA', '操作数 A'], ['opB', '操作数 B'], ['aluOut', 'ALU 输出'], ['storeValue', '存储值'], ['value', '写回值'],
  ['memRead', '读内存', 'bool'], ['memWrite', '写内存', 'bool'], ['regWrite', '写寄存器', 'bool'],
  ['branch', '分支', 'bool'], ['jump', '跳转', 'bool'], ['predictedTaken', '预测跳转', 'bool'], ['taken', '实际跳转', 'bool'],
];
const abi = ['zero', 'ra', 'sp', 'gp', 'tp', 't0', 't1', 't2', 's0/fp', 's1', 'a0', 'a1', 'a2', 'a3', 'a4', 'a5',
  'a6', 'a7', 's2', 's3', 's4', 's5', 's6', 's7', 's8', 's9', 's10', 's11', 't3', 't4', 't5', 't6'];
const numberFormat = new Intl.NumberFormat('zh-CN');
const hex32 = n => `0x${(n >>> 0).toString(16).toUpperCase().padStart(8, '0')}`;
const hexByte = n => n.toString(16).toUpperCase().padStart(2, '0');
const lineEndings = text => text.replace(/\r\n?/g, '\n');

let state = null;
const editorViews = Object.fromEntries(Object.keys(editorModes).map(mode => [mode, { text: '', error: null, x: 0, y: 0, start: 0, end: 0 }]));
let editorMode = 'c';
let loadedProgram = null;
let sourceByPc = new Map();
let disassemblyLines = new Set();
let asmBreakpoints = new Set();
let programmedBreakpoints = new Set();
let busy = false;
let autoRun = null;
let needsRefresh = false;
let activePanel = 'panel-datapath';
let gutterCursor = 1;
let gutterLength = 1;
let gutterFirst = 0;
let gutterLast = 0;
let selectedLatch = 'IF/ID';
let baseline = null;
let registerBase = 'hex';
let traceFrom = null; // null follows the newest page; a selected older page stays put.
let tracePage = null;
let traceProblem = '';
let inspectedRange = { address: 0x10000000, length: 64 };
let memoryPage = null;
let memoryProblem = '';

function node(tag, text, className) {
  const element = document.createElement(tag);
  if (text !== undefined) element.textContent = text;
  if (className) element.className = className;
  return element;
}

function definition(label, value, className) {
  const pair = node('div');
  pair.append(node('dt', label), node('dd', value, className));
  return pair;
}

function rowHeading(text) {
  const cell = node('th', text);
  cell.scope = 'row';
  return cell;
}

function columnHeading(text) {
  const cell = node('th', text);
  cell.scope = 'col';
  return cell;
}

// Translate fixed assembler/API wording without changing source tokens or GCC diagnostics.
const errorLabels = {
  'unterminated string literal': '字符串字面量未闭合',
  'unterminated block comment': '块注释未闭合',
  'unmatched parenthesis': '括号不匹配',
  'empty operand': '操作数为空',
  'expected an integer': '此处应为整数',
  'expected an expression': '此处应为表达式',
  'expected a constant expression': '此处应为常量表达式',
  'duplicate letter in fence mask': 'fence 掩码中有重复字母',
  'segment size limit exceeded': '超出段大小限制',
  'expected a quoted string': '此处应为带引号的字符串',
  'unterminated string escape': '字符串转义序列未结束',
  'expected hexadecimal digits in string escape': '字符串转义序列中应包含十六进制数字',
  'invalid string escape': '无效的字符串转义序列',
  'branch displacement must be even': '分支偏移量必须为偶数',
  'jump displacement must be even': '跳转偏移量必须为偶数',
  'call displacement must be even': 'call 偏移量必须为偶数',
  'invalid label name': '无效的标签名',
  'instructions must be in the text section': '指令必须位于代码段',
  'instruction address must be 4-byte aligned': '指令地址必须按 4 字节对齐',
  '_start must address a complete, 4-byte aligned text word': '_start 必须指向代码段中完整且按 4 字节对齐的机器字',
  'no executable text (expected an instruction or word-sized raw text)': '没有可执行代码（需要指令或机器字大小的原始数据）',
  'unexpected relocation in PC-relative expression': 'PC 相对表达式不应包含重定位',
  'expected memory operand offset(register)': '访存操作数应采用偏移量(寄存器)格式',
  'Breakpoints must be an array of source line numbers': '断点必须是源行号数组',
  'Predictor must be not-taken, taken or bht': '请选择有效的分支预测方式',
  'Use Content-Type: application/json': '请求须使用 Content-Type: application/json',
  'Expected a JSON object': '请求内容必须为 JSON 对象',
  'Memory range exceeds the 32-bit address space': '请求的范围超出 32 位地址空间',
  'source must be a string': '源代码必须为字符串',
  'Assembly source exceeds 1 MiB': '汇编源代码超过 1 MiB',
  'forwarding must be true or false': '请选择开启或关闭数据前递',
  'Provide a lines array': '请提供断点行号数组',
  'Unknown API endpoint': '未知的 API 接口',
  'HTTP request failed': 'HTTP 请求失败',
};
const assemblerFields = {
  integer: '整数', 'integer expression': '整数表达式',
  'hexadecimal string escape': '十六进制字符串转义值', 'octal string escape': '八进制字符串转义值',
  'branch displacement': '分支偏移量', 'jump displacement': '跳转偏移量',
  'segment size for .space': '.space 段大小', 'alignment power': '对齐指数', '8-bit fill': '8 位填充值',
  '8-bit data value': '8 位数据值', '16-bit data value': '16 位数据值', '32-bit data value': '32 位数据值',
  '32-bit immediate': '32 位立即数', 'signed 12-bit immediate': '有符号 12 位立即数', '20-bit immediate': '20 位立即数',
  'shift amount': '移位量', 'signed 32-bit PC-relative displacement': '有符号 32 位 PC 相对偏移量',
};
const quotedErrorLabels = {
  'invalid integer': '无效的整数', 'invalid relocation expression': '无效的重定位表达式',
  'invalid expression near': '此处附近的表达式无效', 'invalid register': '无效的寄存器',
  'invalid fence mask': '无效的 fence 掩码', 'duplicate symbol': '重复定义的符号',
  'invalid global symbol': '无效的全局符号', 'unknown directive': '未知的汇编指令',
  'unknown instruction': '未知的机器指令', 'undefined symbol': '未定义的符号',
};
const requestFields = {
  cycles: '周期数', 'Breakpoint line': '断点行号', address: '地址', length: '长度', from: '起始周期', count: '周期数',
};

function localizeError(message) {
  if (Object.hasOwn(errorLabels, message)) return errorLabels[message];
  let match = /^(.+) out of range$/.exec(message);
  if (match && Object.hasOwn(assemblerFields, match[1])) return `${assemblerFields[match[1]]}超出范围`;
  match = /^([^']+) '([\s\S]*)'$/.exec(message);
  if (match && Object.hasOwn(quotedErrorLabels, match[1])) return `${quotedErrorLabels[match[1]]}：${match[2]}`;
  match = /^(\S+) expects (\d+(?: (?:to|or) \d+)?) operand\(s\)$/.exec(message);
  if (match) return `${match[1]} 需要 ${match[2].replace(' to ', ' 至 ').replace(' or ', ' 或 ')} 个操作数`;
  match = /^(\S+) (takes no operands|expects a symbol|expects at least one operand|expects at least one string)$/.exec(message);
  if (match) {
    const verbs = { 'takes no operands': '不接受操作数', 'expects a symbol': '需要一个符号',
      'expects at least one operand': '至少需要一个操作数', 'expects at least one string': '至少需要一个字符串' };
    return `${match[1]} ${verbs[match[2]]}`;
  }
  match = /^(.+) must be an integer between (\d+) and (\d+)$/.exec(message);
  if (match && Object.hasOwn(requestFields, match[1])) return `${requestFields[match[1]]}必须是 ${match[2]} 到 ${match[3]} 之间的整数`;
  match = /^Invalid (\w+) parameter$/.exec(message);
  if (match && Object.hasOwn(requestFields, match[1])) return `${requestFields[match[1]]}参数无效`;
  return message;
}

async function api(path, body) {
  let response;
  try {
    response = await fetch(`/api/${path}`, body === undefined ? { cache: 'no-store' } : {
      method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
    });
  } catch {
    throw new Error('无法连接到模拟器。');
  }
  const result = await response.json().catch(() => null);
  if (!response.ok || result === null) {
    const unavailable = path === 'compile' && response.status === 503;
    const summary = typeof result?.error === 'string' ? localizeError(result.error) : '';
    const error = new Error(unavailable ? `C 编译不可用（HTTP 503）${summary ? `：${summary}` : '。'}` :
      summary || `模拟器请求失败（HTTP ${response.status}）。`);
    if (Number.isInteger(result?.line) && result.line > 0) error.line = result.line;
    if (typeof result?.diagnostics === 'string') error.diagnostics = result.diagnostics;
    throw error;
  }
  return result;
}

function tellError(id, text = '') {
  const alert = $(id);
  alert.textContent = text;
  alert.hidden = !text;
}

async function perform(work, onError = error => tellError('action-error', error.message)) {
  if (busy) return;
  const previousFocus = document.activeElement;
  busy = true;
  renderControls();
  try {
    await work();
  } catch (error) {
    onError(error);
  } finally {
    try {
      while (needsRefresh) {
        needsRefresh = false;
        await refreshVisible();
      }
    } finally {
      busy = false;
      renderControls();
      if (document.activeElement === document.body && previousFocus?.isConnected && !previousFocus.disabled) {
        previousFocus.focus({ preventScroll: true });
      }
    }
  }
}

function requestRefresh() {
  if (busy) needsRefresh = true;
  else void perform(refreshVisible);
}

function applySnapshot(next, { newRun = false, followLine = false, showEditor } = {}) {
  const oldCycle = state?.metrics?.cycles;
  state = next;
  if (newRun || oldCycle !== state.metrics.cycles) {
    tracePage = null;
    traceProblem = '';
    memoryPage = null;
    memoryProblem = '';
  }
  if (newRun) traceFrom = null;
  if (showEditor) selectEditorMode(showEditor, { reveal: followLine, reload: true });
  else updateLineMarkers(followLine);
  renderSnapshot();
  needsRefresh = true;
}

function draftMatchesProgram() {
  return Boolean(state?.loaded && loadedProgram?.language === editorMode && source.value === loadedProgram.source);
}

function canTranslateDraft() {
  return editorMode !== 'disassembly' && source.value.trim() !== '' && !draftMatchesProgram();
}

function renderControls() {
  const showingLoaded = editorMode === 'disassembly' || draftMatchesProgram();
  const canRun = canTranslateDraft() || (showingLoaded && state?.loaded && !state.halted);
  const mode = $('execution-mode').value;
  const running = autoRun !== null;
  const locked = busy || running;
  $('execution-mode').disabled = locked;
  $('cycle-setting').hidden = mode !== 'multi';
  $('speed-setting').hidden = mode !== 'auto';
  $('cycles').disabled = locked || mode !== 'multi';
  $('auto-speed').disabled = locked || mode !== 'auto';
  $('execute').disabled = !running && (busy || !canRun);
  $('execute').textContent = running ? '暂停' : executionActions[mode];
  $('diagram-pause').hidden = !running;
  $('run-all').disabled = locked || !canRun;
  $('reset').disabled = locked || !state?.loaded;
  $('load').disabled = locked;
  $('import').disabled = locked;
  $('inspect').disabled = locked;
  $('pin-baseline').disabled = locked || !state?.metrics?.cycles;
  $('clear-baseline').disabled = locked;
  source.readOnly = locked || editorMode === 'disassembly';
  $('gutter').setAttribute('aria-disabled', String(locked));
  for (const id of ['forwarding', 'predictor']) $(id).disabled = locked || !state?.config;
  if (!busy && state?.config) {
    $('forwarding').value = String(state.config.forwarding);
    $('predictor').value = state.config.predictor;
  }
  renderTraceControls();
}

function renderExecutionStatus(cycle = state?.metrics.cycles ?? 0) {
  const reasons = {
    empty: '尚未装载程序', ready: '就绪', stepped: '已暂停', breakpoint: '已到达断点',
    halted: '已停止', 'cycle-limit': '已达到周期上限', fault: '运行故障',
  };
  const status = [autoRun ? '自动运行中' : state ? reasons[state.reason] ?? '已暂停' : '模拟器不可用'];
  if (state?.loaded) {
    status.push(loadedProgram?.language === 'c' ? 'C 程序' : '汇编程序');
    status.push(`周期 ${numberFormat.format(cycle)}`);
    if (state.nextIf) {
      status.push(`IF ${hex32(state.nextIf.pc)}`);
      if (state.nextIf.line != null) status.push(`${loadedProgram?.language === 'c' ? '反汇编' : '汇编'}第 ${state.nextIf.line} 行`);
    } else status.push(`PC ${hex32(state.pc)}`);
  }
  if (state?.detail) status.push(state.detail);
  if (canTranslateDraft()) status.push('当前草稿尚未装载');
  const text = status.join(' · ');
  if ($('execution-status').textContent !== text) $('execution-status').textContent = text;
}

function renderSnapshot() {
  const cycle = state?.metrics.cycles ?? 0;
  renderExecutionStatus(cycle);
  const latest = state?.latestEvent;
  const diagnosis = latest ? eventText(latest) : '暂无冒险事件。';
  if ($('latest-diagnosis').textContent !== diagnosis) $('latest-diagnosis').textContent = diagnosis;
  $('latest-diagnosis').closest('.diagnosis').classList.toggle('has-event', Boolean(latest));
  renderDiagram(cycle);
  renderMetrics();
  renderRegisters();
  renderOutput();
  if (!tracePage) renderTrace();
  if (!memoryPage) renderMemory();
}

function renderOutput() {
  const output = state?.output ?? '';
  $('c-output').hidden = !state?.loaded || loadedProgram?.language !== 'c';
  if ($('program-output').textContent !== output) $('program-output').textContent = output;
  $('program-output').hidden = output === '';
  $('output-empty').hidden = output !== '';
  $('output-truncated').hidden = !state?.outputTruncated;
  $('exit-code').textContent = `返回码：${state?.exitCode ?? '—'}`;
}

function eventText(event) {
  const when = `[周期 ${event.cycle}]`;
  return `${when} ${event.message.replace(/^\[(?:Cycle|周期) \d+\]\s*/, '')}`;
}

function nextEditorLine() {
  if (editorMode === 'disassembly' || (editorMode === 'asm' && draftMatchesProgram())) {
    return state?.nextIf?.line;
  }
  return null;
}

function syncEditorScroll() {
  const y = source.scrollTop;
  const lineHeight = parseFloat(getComputedStyle(source).lineHeight);
  // Overscan a few lines; the textarea retains the native scroll range and selection.
  const visibleFirst = Math.min(gutterLength, Math.floor(y / lineHeight) + 1);
  const visibleLast = Math.min(gutterLength, Math.ceil((y + source.clientHeight) / lineHeight));
  const first = Math.max(1, visibleFirst - 3);
  const last = Math.min(gutterLength, visibleLast + 3);
  if (first !== gutterFirst || last !== gutterLast) drawGutter(first, last, visibleFirst);
  paintGutter(visibleFirst, visibleLast);
  gutter.style.transform = `translateY(${(first - 1) * lineHeight - y}px)`;
  moveMarker('if-line', nextEditorLine(), lineHeight, y);
  moveMarker('error-line', editorViews[editorMode].error?.line, lineHeight, y);
}

function moveMarker(id, line, height, scrollTop) {
  const marker = $(id);
  marker.hidden = !(line > 0 && line <= gutterLength);
  if (!marker.hidden) marker.style.transform = `translateY(${(line - 1) * height - scrollTop}px)`;
}

function isBreakpointLine(line) {
  return editorMode === 'asm' || (editorMode === 'disassembly' && disassemblyLines.has(line));
}

function findBreakpointLine(line, direction, bound) {
  for (; direction > 0 ? line <= bound : line >= bound; line += direction) {
    if (isBreakpointLine(line)) return line;
  }
  return null;
}

function drawGutter(first, last, visibleFirst) {
  const focused = gutter.contains(document.activeElement) ? Number(document.activeElement.dataset.line) : null;
  gutterFirst = first;
  gutterLast = last;
  const lines = document.createDocumentFragment();
  for (let line = first; line <= last; line += 1) {
    const interactive = isBreakpointLine(line);
    const item = node(interactive ? 'button' : 'span', String(line), interactive ? undefined : 'line-number');
    item.dataset.line = String(line);
    if (interactive) {
      item.type = 'button';
      item.setAttribute('aria-label', `第 ${line} 行断点`);
    }
    lines.append(item);
  }
  gutter.replaceChildren(lines);
  if (focused !== null) {
    const line = focused >= first && focused <= last && isBreakpointLine(focused) ? focused :
      findBreakpointLine(visibleFirst, 1, last);
    if (line !== null) gutterButton(line)?.focus({ preventScroll: true });
  }
}

function gutterButton(line) {
  return gutter.children[line - gutterFirst];
}

function paintGutter(first, last) {
  const nextLine = nextEditorLine();
  const errorLine = editorViews[editorMode].error?.line;
  const breakpoints = editorMode === 'asm' ? asmBreakpoints : programmedBreakpoints;
  const tabStop = gutterCursor >= first && gutterCursor <= last && isBreakpointLine(gutterCursor) ? gutterCursor :
    findBreakpointLine(first, 1, last);
  for (const item of gutter.children) {
    const line = Number(item.dataset.line);
    if (item.tagName === 'BUTTON') {
      item.tabIndex = line === tabStop ? 0 : -1;
      item.setAttribute('aria-pressed', String(breakpoints.has(line)));
    }
    item.classList.toggle('next-line', line === nextLine);
    item.classList.toggle('invalid-line', line === errorLine);
    if (line === nextLine) item.setAttribute('aria-current', 'location');
    else item.removeAttribute('aria-current');
  }
}

function updateLineMarkers(reveal = false) {
  const nextLine = nextEditorLine();
  if (reveal && nextLine) revealLine(nextLine);
  syncEditorScroll();
}

function revealLine(line) {
  if (line > gutterLength) return;
  const style = getComputedStyle(source);
  const height = parseFloat(style.lineHeight);
  const top = parseFloat(style.paddingTop) + (line - 1) * height;
  if (top < source.scrollTop || top + height > source.scrollTop + source.clientHeight) {
    source.scrollTop = Math.max(0, top - (source.clientHeight - height) / 2);
  }
}

function focusError() {
  const line = editorViews[editorMode].error?.line;
  if (!line) return;
  const lines = source.value.split('\n');
  if (line > lines.length) return;
  let start = 0;
  for (let i = 0; i < line - 1; i += 1) start += lines[i].length + 1;
  source.focus({ preventScroll: true });
  source.setSelectionRange(start, start + lines[line - 1].length);
  revealLine(line);
  syncEditorScroll();
}

function renderEditorError() {
  const error = editorViews[editorMode].error;
  const line = error?.line;
  const diagnostics = error?.diagnostics ?? '';
  if (error) source.setAttribute('aria-invalid', 'true');
  else source.removeAttribute('aria-invalid');
  $('assembly-error').hidden = !error;
  $('error-location').hidden = !line;
  $('error-location').textContent = line ? `第 ${line} 行` : '';
  $('error-text').textContent = error?.message ?? '';
  $('compiler-diagnostics').textContent = diagnostics;
  $('compiler-diagnostics').hidden = diagnostics === '';
}

function showEditorError(error = null) {
  editorViews[editorMode].error = error;
  renderEditorError();
  if (error?.line) revealLine(error.line);
  updateLineMarkers();
}

function selectEditorMode(mode, { focus = false, reveal = false, reload = false } = {}) {
  if (mode === editorMode && !reload) return;
  if (!reload) {
    Object.assign(editorViews[editorMode], {
      text: source.value, x: source.scrollLeft, y: source.scrollTop,
      start: source.selectionStart, end: source.selectionEnd,
    });
  }
  editorMode = mode;
  const view = editorViews[mode];
  const selectedTab = editorTabs.find(tab => tab.dataset.mode === mode);
  const labels = editorModes[mode];
  for (const tab of editorTabs) {
    tab.hidden = tab.dataset.mode === 'disassembly' && loadedProgram?.language !== 'c';
    tab.tabIndex = tab === selectedTab ? 0 : -1;
    tab.setAttribute('aria-selected', String(tab === selectedTab));
  }
  $('editor-panel').setAttribute('aria-labelledby', selectedTab.id);
  source.setAttribute('aria-label', labels.label);
  $('editor-hint').textContent = labels.hint;
  $('load').hidden = !labels.load;
  $('load').textContent = labels.load ?? '';
  $('gutter').setAttribute('aria-label', mode === 'c' ? '行号' : '行断点（用上、下方向键移动）');
  source.value = view.text;
  source.setSelectionRange(view.start, view.end);
  source.scrollTop = view.y;
  source.scrollLeft = view.x;
  gutterLength = view.text.split('\n').length;
  sizeGutter();
  gutterCursor = 1;
  gutterFirst = 0;
  renderEditorError();
  updateLineMarkers(reveal);
  renderExecutionStatus();
  renderControls();
  if (focus) selectedTab.focus({ preventScroll: true });
}

function sizeGutter() {
  $('gutter').style.setProperty('--gutter-digits', String(gutterLength).length);
}

function breakpointLines(lines) {
  return Array.from(lines).sort((a, b) => a - b);
}

async function sendBreakpoints(next) {
  const result = await api('breakpoints', { lines: breakpointLines(next) });
  programmedBreakpoints = new Set(result.breakpoints ?? next);
  if (editorMode === 'asm') asmBreakpoints = new Set(programmedBreakpoints);
  applySnapshot(result);
}

function alignBreakpointsForRun() {
  if (editorMode !== 'asm' || !draftMatchesProgram()) return;
  if (asmBreakpoints.size !== programmedBreakpoints.size || [...asmBreakpoints].some(line => !programmedBreakpoints.has(line))) {
    return sendBreakpoints(asmBreakpoints);
  }
}

const stageStates = { STALL: '停顿', FLUSH: '冲刷' };

function renderDiagram(cycle) {
  const s = state?.signals ?? {};
  for (const [index, { column, instruction, detail }] of stageColumns.entries()) {
    const slot = state?.stages?.[index];
    if (!slot) {
      column.removeAttribute('data-state');
      instruction.textContent = '空闲';
      detail.textContent = '';
      instruction.removeAttribute('title');
      continue;
    }
    const text = slot.text ?? '取指失败';
    const address = `0x${slot.pc.toString(16).toUpperCase()}`;
    const hazard = stageStates[slot.state];
    column.dataset.state = slot.state;
    instruction.textContent = text;
    detail.textContent = hazard ? `${hazard} · ${address}` : address;
    instruction.title = `${text} · PC ${hex32(slot.pc)} · 指令 #${slot.id}`;
  }
  const paths = [
    ['pc-imem', s.fetch], ['imem-ifid', s.fetch, false, s.flush],
    ['ifid-reg', s.decode, false, s.stall || s.flush], ['ifid-imm', s.decode, false, s.stall || s.flush],
    ['reg-idex', s.decode, false, s.stall || s.flush], ['imm-idex', s.decode, false, s.stall || s.flush],
    ['idex-alu', s.execute], ['idex-branch', s.flush || state?.latches?.['EX/MEM']?.branch || state?.latches?.['EX/MEM']?.jump, false, s.flush],
    ['alu-exmem', s.execute], ['exmem-dmem', s.memRead || s.memWrite], ['mem-wb', s.memRead],
    ['exmem-memwb', s.memory && !(s.memRead || s.memWrite)], ['memwb-mux', s.writeback], ['wb-reg', s.regWrite],
    ['fwd-ex-a', false, s.fwdA && s.fwdExA], ['fwd-ex-b', false, s.fwdB && s.fwdExB],
    ['fwd-mem-a', false, s.fwdA && s.fwdMemA], ['fwd-mem-b', false, s.fwdB && s.fwdMemB],
    ['branch-pc', false, false, s.flush], ['hazard-ifid', false, false, s.stall || s.flush],
    ['hazard-idex', false, false, s.stall || s.flush],
  ];
  for (const [name, active, forward, hazard] of paths) {
    const wire = $(`wire-${name}`);
    wire.classList.toggle('active', Boolean(active && !hazard));
    wire.classList.toggle('forward', Boolean(forward));
    wire.classList.toggle('hazard', Boolean(hazard));
  }
  $('block-hazard').classList.toggle('hazard', Boolean(s.stall || s.flush));
  $('diagram-cycle').textContent = `周期 ${numberFormat.format(cycle)}`;
  renderLatch(cycle);
}

function renderLatch(cycle = state?.metrics.cycles ?? 0) {
  const latch = state?.latches[selectedLatch];
  const title = `${selectedLatch} 寄存器详情`;
  if ($('latch-title').textContent !== title) $('latch-title').textContent = title;
  $('latch-cycle').textContent = `周期 ${numberFormat.format(cycle)} 结束后`;
  $('latch-empty').hidden = Boolean(latch);
  $('latch-instruction').hidden = !latch;
  $('latch-values').hidden = !latch;
  if (!latch) {
    $('latch-instruction').textContent = '';
    $('latch-values').replaceChildren();
    return;
  }
  $('latch-instruction').textContent = latch.text || sourceByPc.get(latch.pc)?.text || latch.mnemonic || '—';
  const fields = [];
  for (const [key, label, format] of latchFields) {
    const value = latch[key];
    if (value === undefined || value === null) continue;
    if (key === 'word' && latch.width === 2) {
      fields.push(definition(label, `0x${value.toString(16).toUpperCase().padStart(4, '0')}`, 'mono'));
      continue;
    }
    const display = format === 'bool' ? (value ? '1 · 是' : '0 · 否') : format ? String(value) : hex32(value);
    fields.push(definition(label, display, 'mono'));
  }
  $('latch-values').replaceChildren(...fields);
}

function metricValue(metrics, key) {
  const value = metrics?.[key];
  if (key === 'predictionAccuracy' && value != null && metrics.branches > 0) {
    return metrics.correctPredictions / metrics.branches;
  }
  return value;
}

function formatMetric(key, value) {
  if (value == null) return '—';
  if (key === 'cpi') return value.toFixed(2);
  if (key === 'predictionAccuracy') return `${(100 * value).toFixed(1)}%`;
  return numberFormat.format(value);
}

function formatDelta(key, change) {
  if (key === 'cpi') return change.toFixed(2);
  if (key === 'predictionAccuracy') return `${(100 * change).toFixed(1)} 个百分点`;
  return numberFormat.format(change);
}

function describeConfig(config) {
  return `数据前递：${config.forwarding ? '开启' : '关闭'} · ${predictors[config.predictor]}`;
}

function renderMetrics() {
  const metrics = state?.metrics;
  $('metrics').replaceChildren(...metricFields.map(([key, label]) => definition(label, formatMetric(key, metricValue(metrics, key)), 'mono')));
  $('baseline-empty').hidden = Boolean(baseline);
  $('baseline-details').hidden = !baseline;
  if (!baseline) return;
  $('baseline-config').replaceChildren(definition('基准配置', describeConfig(baseline.config)), definition('当前配置', describeConfig(state.config)));
  $('comparison').replaceChildren(...metricFields.map(([key, label]) => {
    const before = metricValue(baseline.metrics, key);
    const after = metricValue(metrics, key);
    const delta = before == null || after == null ? null : after - before;
    const magnitude = delta === null ? null : formatDelta(key, Math.abs(delta));
    const sign = delta && parseFloat(magnitude) !== 0 ? (delta > 0 ? '+' : '−') : '';
    const color = sign && key !== 'retired' ? ((key === 'predictionAccuracy' ? delta > 0 : delta < 0) ? ' better' : ' worse') : '';
    const row = node('tr');
    row.append(rowHeading(label), node('td', formatMetric(key, before), 'mono'), node('td', formatMetric(key, after), 'mono'),
      node('td', delta === null ? '—' : `${sign}${magnitude}`, `mono${color}`));
    return row;
  }));
}

function latestTraceStart(cycles) {
  return Math.max(1, Math.floor(Math.max(0, cycles - 1) / pageSize) * pageSize + 1);
}

function desiredTraceStart(cycles) {
  return Math.min(traceFrom ?? latestTraceStart(cycles), latestTraceStart(cycles));
}

function renderTraceControls() {
  const cycles = state?.metrics.cycles ?? 0;
  const first = desiredTraceStart(cycles);
  $('trace-prev').disabled = busy || first <= 1;
  $('trace-next').disabled = busy || first >= latestTraceStart(cycles);
  $('trace-latest').disabled = busy || first >= latestTraceStart(cycles);
}

function renderTrace() {
  const frames = tracePage?.frames ?? [];
  const events = tracePage?.events ?? [];
  const hasFrames = frames.length > 0;
  const range = hasFrames ? `周期 ${frames[0].cycle}–${frames.at(-1).cycle}（共 ${numberFormat.format(tracePage.lastCycle)}）` : '';
  $('trace-empty').hidden = hasFrames;
  $('trace-empty').textContent = traceProblem || (!state?.metrics.cycles ? '暂无周期记录。' : '尚未读取流水线记录。');
  $('trace-range').textContent = range || (state?.metrics.cycles ? `已记录 ${numberFormat.format(state.metrics.cycles)} 个周期` : '暂无周期');
  $('log-range').textContent = range;
  $('trace-table').hidden = !hasFrames;
  $('trace-head').replaceChildren();
  $('trace-body').replaceChildren();
  $('log-empty').hidden = events.length !== 0;
  $('log-empty').textContent = traceProblem ? '无法读取这一页的冒险事件。' : '这一页没有冒险事件。';
  $('hazard-log').replaceChildren(...events.map(event => node('li', eventText(event))));
  if (!hasFrames) return;

  const header = node('tr');
  header.append(columnHeading('指令'), ...frames.map(frame => columnHeading(String(frame.cycle))));
  $('trace-head').append(header);
  const instructions = new Map();
  frames.forEach((frame, index) => {
    for (const slot of frame.slots) {
      if (slot === null) continue;
      if (!instructions.has(slot.id)) instructions.set(slot.id, { pc: slot.pc, cycles: new Map() });
      const { cycles } = instructions.get(slot.id);
      if (!cycles.has(index)) cycles.set(index, []);
      cycles.get(index).push(slot.state);
    }
  });
  const rows = document.createDocumentFragment();
  for (const [id, instruction] of [...instructions.entries()].sort(([a], [b]) => a - b)) {
    const sourceInfo = sourceByPc.get(instruction.pc);
    const label = sourceInfo?.text.trim() || '指令';
    const location = `#${id} · ${hex32(instruction.pc)}${sourceInfo ? ` · 第 ${sourceInfo.line} 行` : ''}`;
    const row = node('tr');
    const heading = rowHeading();
    heading.title = `${label} (${location})`;
    heading.append(node('span', label, 'trace-source mono'), node('span', location, 'trace-location mono'));
    row.append(heading);
    for (let i = 0; i < frames.length; i += 1) {
      const stages = instruction.cycles.get(i) ?? [];
      const color = stages.includes('FLUSH') ? 'FLUSH' : stages.includes('STALL') ? 'STALL' : stages[0];
      const labels = stages.map(stage => stage === 'STALL' ? '停顿' : stage === 'FLUSH' ? '冲刷' : stage);
      row.append(node('td', labels.join(' / '), color ? `trace-slot stage-${color.toLowerCase()}` : 'trace-slot'));
    }
    rows.append(row);
  }
  $('trace-body').append(rows);
}

async function loadTrace() {
  const cycles = state?.metrics.cycles ?? 0;
  if (!cycles) return;
  const from = desiredTraceStart(cycles);
  if (tracePage?.firstCycle === from && tracePage.lastCycle === cycles) return;
  traceProblem = '';
  try {
    tracePage = await api(`trace?from=${from}&count=${pageSize}`);
  } catch (error) {
    tracePage = null;
    traceProblem = error.message;
  }
  renderTrace();
}

function selectTracePage(offset) {
  if (busy) return;
  const cycles = state?.metrics.cycles ?? 0;
  const latest = latestTraceStart(cycles);
  const next = offset === null ? latest : Math.max(1, Math.min(latest, desiredTraceStart(cycles) + offset * pageSize));
  traceFrom = next === latest ? null : next;
  $('trace-scroll').scrollTo(0, 0);
  requestRefresh();
}

function renderRegisters() {
  const last = state?.lastWrite;
  $('last-write').textContent = last == null ? '最近写入：—' : `最近写入：x${last} (${abi[last]})`;
  $('hex').setAttribute('aria-pressed', String(registerBase === 'hex'));
  $('dec').setAttribute('aria-pressed', String(registerBase === 'dec'));
  $('register-grid').replaceChildren(...abi.map((name, index) => {
    const item = node('li', undefined, `mono${last === index ? ' last-modified' : ''}`);
    const indexLine = node('div');
    const value = state?.registers[index];
    indexLine.append(node('span', `x${index}`, 'register-name'), node('span', ` ${name}`, 'abi-name'));
    item.append(indexLine, node('div', value == null ? '—' : registerBase === 'hex' ? hex32(value) : String(value | 0), 'register-value'));
    return item;
  }));
}

function renderMemory() {
  tellError('memory-error', memoryProblem);
  const bytes = memoryPage?.bytes ?? [];
  $('memory-empty').hidden = bytes.length !== 0;
  $('memory-table').hidden = bytes.length === 0;
  $('memory-range').textContent = bytes.length ? `${hex32(memoryPage.address)} – ${hex32(memoryPage.address + bytes.length - 1)} · ${bytes.length} 字节` : '';
  $('memory-head').replaceChildren();
  $('memory-body').replaceChildren();
  if (!bytes.length) return;
  const width = 16;
  const head = node('tr');
  head.append(columnHeading('地址'));
  for (let i = 0; i < width; i += 1) head.append(columnHeading(i.toString(16).toUpperCase()));
  $('memory-head').append(head);
  const rows = document.createDocumentFragment();
  for (let i = 0; i < bytes.length; i += width) {
    const row = node('tr');
    row.append(rowHeading(hex32(memoryPage.address + i)));
    for (let j = 0; j < width; j += 1) row.append(node('td', i + j < bytes.length ? hexByte(bytes[i + j]) : ''));
    rows.append(row);
  }
  $('memory-body').append(rows);
}

async function loadMemory() {
  const { address, length } = inspectedRange;
  memoryProblem = '';
  try {
    memoryPage = await api(`memory?address=${hex32(address)}&length=${length}`);
  } catch (error) {
    memoryPage = null;
    memoryProblem = error.message;
  }
  renderMemory();
}

async function refreshVisible() {
  if (activePanel === 'panel-pipeline') await loadTrace();
  else if (activePanel === 'panel-registers' && state?.loaded && !memoryPage) await loadMemory();
}

function activateTab(tab, focus = false) {
  activePanel = tab.getAttribute('aria-controls');
  for (const item of tabs) {
    item.tabIndex = item === tab ? 0 : -1;
    item.setAttribute('aria-selected', String(item === tab));
    $(item.getAttribute('aria-controls')).hidden = item !== tab;
  }
  if (focus) tab.focus();
  if ((activePanel === 'panel-pipeline' && state?.metrics.cycles) || (activePanel === 'panel-registers' && state?.loaded && !memoryPage)) {
    requestRefresh();
  }
}

function fitDiagram(fit) {
  const region = $('diagram-scroll');
  region.classList.toggle('fit', fit);
  $('diagram-fit').setAttribute('aria-pressed', String(fit));
  if (fit) region.scrollLeft = 0;
}

$('diagram-fit').addEventListener('click', event => {
  fitDiagram(event.currentTarget.getAttribute('aria-pressed') !== 'true');
});
$('diagram-pause').addEventListener('click', () => stopAutoRun());

function adjacentTab(items, tab, key) {
  const index = items.indexOf(tab);
  return items[{
    ArrowLeft: (index + items.length - 1) % items.length,
    ArrowRight: (index + 1) % items.length, Home: 0, End: items.length - 1,
  }[key]];
}

for (const tab of tabs) {
  tab.addEventListener('click', () => activateTab(tab));
  tab.addEventListener('keydown', event => {
    const next = adjacentTab(tabs, tab, event.key);
    if (!next) return;
    event.preventDefault();
    activateTab(next, true);
  });
}

for (const tab of editorTabs) {
  tab.addEventListener('click', () => {
    if (!busy && !autoRun) selectEditorMode(tab.dataset.mode, { reveal: true });
  });
  tab.addEventListener('keydown', event => {
    if (busy || autoRun) return;
    const next = adjacentTab(editorTabs.filter(item => !item.hidden), tab, event.key);
    if (!next) return;
    event.preventDefault();
    selectEditorMode(next.dataset.mode, { focus: true, reveal: true });
  });
}

for (const block of latchBlocks) {
  const select = () => {
    selectedLatch = block.dataset.latch;
    for (const item of latchBlocks) {
      item.setAttribute('aria-pressed', String(item === block));
      item.classList.toggle('selected', item === block);
    }
    renderLatch();
  };
  block.addEventListener('click', select);
  block.addEventListener('keydown', event => {
    if (event.key !== 'Enter' && event.key !== ' ') return;
    event.preventDefault();
    select();
  });
}

source.addEventListener('input', () => {
  gutterLength = source.value.split('\n').length;
  sizeGutter();
  if (editorMode === 'asm') asmBreakpoints = new Set([...asmBreakpoints].filter(line => line <= gutterLength));
  gutterCursor = Math.min(gutterCursor, gutterLength);
  showEditorError();
  renderExecutionStatus();
  renderControls();
});
source.addEventListener('scroll', syncEditorScroll);
window.addEventListener('resize', syncEditorScroll);
$('error-location').addEventListener('click', focusError);

gutter.addEventListener('click', event => {
  const button = event.target.closest('button[data-line]');
  if (!button || busy || autoRun) return;
  const line = Number(button.dataset.line);
  gutterCursor = line;
  const next = new Set(editorMode === 'asm' ? asmBreakpoints : programmedBreakpoints);
  if (next.has(line)) next.delete(line);
  else next.add(line);
  if (editorMode === 'disassembly' || draftMatchesProgram()) {
    tellError('action-error');
    void perform(() => sendBreakpoints(next));
  } else {
    asmBreakpoints = next;
    updateLineMarkers();
  }
});

gutter.addEventListener('keydown', event => {
  if (busy || autoRun) return;
  const line = Number(event.target.dataset.line);
  if (!line) return;
  const direction = { ArrowUp: -1, ArrowDown: 1 }[event.key];
  if (!direction) return;
  event.preventDefault();
  const next = findBreakpointLine(line + direction, direction, direction === 1 ? gutterLength : 1);
  if (next === null) return;
  gutterCursor = next;
  revealLine(next);
  updateLineMarkers();
  gutterButton(next)?.focus({ preventScroll: true });
});

$('import').addEventListener('click', () => $('import-file').click());
$('import-file').addEventListener('change', event => {
  const file = event.currentTarget.files[0];
  event.currentTarget.value = '';
  if (!file || autoRun) return;
  void perform(async () => {
    if (!/\.(c|s|asm)$/i.test(file.name)) throw new Error('请选择本地 .c、.s 或 .asm 文件。');
    const mode = /\.c$/i.test(file.name) ? 'c' : 'asm';
    const text = lineEndings(await file.text());
    selectEditorMode(mode);
    Object.assign(editorViews[mode], { text, error: null, x: 0, y: 0, start: 0, end: 0 });
    if (mode === 'asm') asmBreakpoints = new Set();
    selectEditorMode(mode, { reload: true });
  }, showEditorError);
});

function rememberProgram(result, language, text, fallbackBreakpoints = []) {
  loadedProgram = { language, source: lineEndings(result.source ?? text) };
  const map = result.sourceMap ?? [];
  sourceByPc = new Map(map.map(item => [item.pc, item]));
  programmedBreakpoints = new Set(result.breakpoints ?? fallbackBreakpoints);
  if (language === 'asm') {
    asmBreakpoints = new Set(programmedBreakpoints);
  } else {
    disassemblyLines = new Set(map.map(item => item.line));
    Object.assign(editorViews.disassembly, { text: result.disassembly, x: 0, y: 0, start: 0, end: 0 });
  }
}

async function translateDraft({ focusDisassembly = false } = {}) {
  const language = editorMode;
  const text = source.value;
  const lines = language === 'asm' ? breakpointLines(asmBreakpoints) : [];
  showEditorError();
  $('execution-status').textContent = language === 'c' ? '正在编译并装载 C 程序…' : '正在汇编并装载…';
  let result;
  try {
    result = language === 'c' ? await api('compile', { source: text }) :
      await api('load', { source: text, breakpoints: lines });
  } catch (error) {
    showEditorError(error);
    renderExecutionStatus();
    return false;
  }
  Object.assign(editorViews[language], {
    text, x: source.scrollLeft, y: source.scrollTop, start: source.selectionStart, end: source.selectionEnd,
  });
  rememberProgram(result, result.language ?? language, text, lines);
  if (baseline && (baseline.source !== loadedProgram.source || baseline.language !== loadedProgram.language)) baseline = null;
  applySnapshot(result, { newRun: true, followLine: true, showEditor: language === 'c' ? 'disassembly' : 'asm' });
  if (language === 'c' && focusDisassembly) $('tab-disassembly').focus({ preventScroll: true });
  return true;
}

$('load').addEventListener('click', () => {
  tellError('action-error');
  void perform(() => translateDraft({ focusDisassembly: true }));
});

async function prepareRun(path) {
  if (canTranslateDraft() && !await translateDraft()) return false;
  if (path === 'run') await alignBreakpointsForRun();
  return true;
}

function execute(path, body = {}) {
  tellError('action-error');
  void perform(async () => {
    if (path !== 'reset' && !await prepareRun(path)) return;
    applySnapshot(await api(path, body), { newRun: path === 'reset', followLine: true });
  });
}

function stopAutoRun() {
  if (!autoRun) return;
  clearTimeout(autoRun.timer);
  autoRun = null;
  const focusDiagram = document.activeElement === $('diagram-pause');
  renderControls();
  renderExecutionStatus();
  if (focusDiagram) $('diagram-fit').focus({ preventScroll: true });
}

function autoRunError(error) {
  stopAutoRun();
  tellError('action-error', error.message);
}

function scheduleAutoCycle(run, delay) {
  if (autoRun === run) run.timer = setTimeout(() => void autoCycle(run), delay);
}

async function autoCycle(run) {
  if (autoRun !== run) return;
  if (busy) {
    scheduleAutoCycle(run, run.interval);
    return;
  }
  const started = performance.now();
  await perform(async () => {
    const next = await api('run', { cycles: 1 });
    if (next.halted || next.reason === 'breakpoint') stopAutoRun();
    applySnapshot(next, { followLine: true });
  }, autoRunError);
  scheduleAutoCycle(run, Math.max(0, run.interval - (performance.now() - started)));
}

async function startAutoRun(speed) {
  tellError('action-error');
  const run = { interval: 1000 / speed, timer: null };
  autoRun = run;
  renderExecutionStatus();
  await perform(async () => {
    if (!await prepareRun('run')) {
      stopAutoRun();
      return;
    }
    if (autoRun !== run) return;
    activateTab($('tab-datapath'));
    fitDiagram(true);
    $('diagram-card').scrollIntoView({ block: 'nearest', inline: 'nearest' });
    $('diagram-pause').focus({ preventScroll: true });
  }, autoRunError);
  scheduleAutoCycle(run, 0);
}

$('reset').addEventListener('click', () => execute('reset'));
$('run-all').addEventListener('click', () => execute('run'));
$('execution-mode').addEventListener('change', renderControls);
$('run-form').addEventListener('submit', event => {
  event.preventDefault();
  if (autoRun) {
    stopAutoRun();
    return;
  }
  if (busy) return;
  switch ($('execution-mode').value) {
    case 'step': execute('step'); break;
    case 'multi': execute('run', { cycles: $('cycles').valueAsNumber }); break;
    case 'auto': void startAutoRun($('auto-speed').valueAsNumber); break;
  }
});

function configure() {
  const forwarding = $('forwarding').value === 'true';
  const predictor = $('predictor').value;
  if (!state || (state.config.forwarding === forwarding && state.config.predictor === predictor)) return;
  tellError('action-error');
  void perform(async () => {
    applySnapshot(await api('config', { forwarding, predictor }), { newRun: true, followLine: true });
  });
}
$('forwarding').addEventListener('change', configure);
$('predictor').addEventListener('change', configure);

$('pin-baseline').addEventListener('click', () => {
  if (!state?.metrics.cycles) return;
  baseline = { metrics: { ...state.metrics }, config: { ...state.config }, ...loadedProgram };
  renderMetrics();
});
$('clear-baseline').addEventListener('click', () => {
  baseline = null;
  renderMetrics();
  $('pin-baseline').focus();
});
$('trace-prev').addEventListener('click', () => selectTracePage(-1));
$('trace-next').addEventListener('click', () => selectTracePage(1));
$('trace-latest').addEventListener('click', () => selectTracePage(null));

for (const base of ['hex', 'dec']) {
  $(base).addEventListener('click', () => {
    registerBase = base;
    renderRegisters();
  });
}

$('memory-form').addEventListener('submit', event => {
  event.preventDefault();
  const input = $('address').value.trim();
  const address = /^(?:0x[\da-f]+|\d+)$/i.test(input) ? Number(input) : NaN;
  const length = $('length').valueAsNumber;
  if (!Number.isInteger(address) || address > 0xFFFFFFFF) {
    tellError('memory-error', '请输入十六进制或十进制的 32 位地址。');
    $('address').focus();
    return;
  }
  if (!Number.isInteger(length) || length < 1 || length > 1024) return;
  if (address + length > 0x100000000) {
    tellError('memory-error', '请求的范围超出 32 位地址空间。');
    $('length').focus();
    return;
  }
  void perform(async () => {
    inspectedRange = { address, length };
    await loadMemory();
  });
});

selectEditorMode('c', { reload: true });
$('execution-status').textContent = '正在连接模拟器…';
void perform(async () => {
  const result = await api('state');
  if (result.loaded) {
    rememberProgram(result, result.language ?? 'asm', '');
    editorViews[loadedProgram.language].text = loadedProgram.source;
  }
  applySnapshot(result, { followLine: true, showEditor: 'c' });
}, error => {
  renderSnapshot();
  tellError('action-error', error.message);
});
