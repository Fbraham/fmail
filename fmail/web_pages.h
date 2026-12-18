#pragma once
namespace web_pages
{

	inline constexpr const char* k_index_html = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>fmail</title>
<link rel="stylesheet" href="/app.css">
</head>

<body>

<div id="login" class="login-wrap">
  <form id="login-form" class="login-card" autocomplete="on">
    <h1>fmail</h1>
    <p class="sub">欢迎登陆</p>
    <div class="tabs">
      <button type="button" id="tab-login" class="tab on">登录</button>
      <button type="button" id="tab-reg" class="tab">注册</button>
    </div>
    <input id="f-name" name="name" placeholder="用户名（字母数字 . _ + -）" autocomplete="username">
    <input id="f-pass" name="pass" type="password" placeholder="密码（至少 6 位）" autocomplete="current-password">
    <input id="f-nick" name="nick" class="hide" placeholder="昵称（可选）">
    <div id="f-msg" class="msg"></div>
    <button id="f-submit" class="primary" type="submit">登录</button>
  </form>
</div>

<div id="app" class="app hide">
  <aside class="col-folders">
    <div class="me">
      <div class="avatar" id="me-avatar">?</div>
      <div class="me-txt"><b id="me-name">-</b><span id="me-nick"></span></div>
    </div>
    <button class="folder on" data-box="inbox">收件箱<span class="badge hide" id="unread-badge">0</span></button>
    <button class="folder" data-box="sent">已发送</button>
    <div class="gap"></div>
    <button id="btn-compose" class="primary">写邮件</button>
    <button id="btn-refresh">刷新</button>
    <button id="btn-logout">退出登录</button>
    <div class="gap"></div>
    <div class="search">
      <input id="q" placeholder="搜索主题">
      <label class="cb"><input type="checkbox" id="deep"> 正文</label>
      <button id="btn-search">搜索</button>
      <button id="btn-clear" class="hide">清除搜索</button>
    </div>
    <div class="stat" id="stat"></div>
  </aside>

  <section class="col-list">
    <div class="list-head">
      <b id="list-title">收件箱</b>
      <span id="list-count"></span>
    </div>
    <div id="viewport" class="viewport">
      <div id="spacer"></div>
      <div id="rows"></div>
    </div>
    <div id="list-empty" class="empty hide">这里还没有邮件</div>
  </section>

  <section class="col-detail" id="detail">
    <div class="empty">从左边挑一封</div>
  </section>
</div>

<div id="compose" class="modal hide">
  <div class="modal-card">
    <div class="modal-head"><b>写邮件</b><button id="c-close" class="x">×</button></div>
    <input id="c-to" placeholder="收件人（多个用逗号隔开）">
    <input id="c-subject" placeholder="主题">
    <textarea id="c-body" placeholder="正文……"></textarea>
    <div class="attach-row">
      <label class="file-btn">选择附件<input type="file" id="c-file" multiple></label>
      <span class="hint">单个最大 8MB</span>
    </div>
    <ul id="c-atts" class="att-list"></ul>
    <div id="c-msg" class="msg"></div>
    <div class="modal-foot">
      <button id="c-send" class="primary">发送</button>
      <button id="c-cancel">取消</button>
    </div>
  </div>
</div>

<script src="/app.js"></script>
</body>
</html>
)HTML";

	inline constexpr const char* k_app_css = R"CSS(* { box-sizing: border-box; }
html, body { height: 100%; margin: 0; }
body {
  font: 14px/1.6 "Segoe UI", "Microsoft YaHei", system-ui, sans-serif;
  color: #1f2328; background: #f6f7f9;
}
.hide { display: none !important; }
button {
  font: inherit; color: #1f2328; background: #fff;
  border: 1px solid #d8dce3; border-radius: 8px;
  padding: 7px 12px; cursor: pointer;
}
button:hover { background: #f3f5f8; }
button:disabled { opacity: .5; cursor: default; }
button.primary { background: #2f6fed; border-color: #2f6fed; color: #fff; }
button.primary:hover { background: #2861d4; }
input, textarea {
  font: inherit; width: 100%; padding: 8px 10px;
  border: 1px solid #d8dce3; border-radius: 8px; background: #fff;
}
input:focus, textarea:focus { outline: 2px solid #bcd2fb; border-color: #8fb4f6; }
.msg { min-height: 20px; font-size: 13px; color: #c0362c; }
.msg.ok { color: #1a7f37; }

.login-wrap { height: 100%; display: flex; align-items: center; justify-content: center; }
.login-card {
  width: 350px; background: #fff; border: 1px solid #e4e7ec;
  border-radius: 14px; padding: 28px; display: flex; flex-direction: column; gap: 10px;
}
.login-card h1 { margin: 0; font-size: 26px; letter-spacing: 1px; }
.login-card .sub { margin: -4px 0 8px; font-size: 13px; color: #6b7280; }
.tabs { display: flex; gap: 6px; margin-bottom: 4px; }
.tab { flex: 1; }
.tab.on { background: #eef4ff; border-color: #8fb4f6; color: #1c4fd0; }

.app { height: 100%; display: flex; }

.col-folders {
  width: 200px; flex: none; background: #fff; border-right: 1px solid #e4e7ec;
  padding: 12px; display: flex; flex-direction: column; gap: 6px; overflow: auto;
}
.col-folders .gap { height: 6px; }
.me { display: flex; align-items: center; gap: 10px; padding: 4px 2px 10px; }
.avatar {
  width: 36px; height: 36px; border-radius: 50%; background: #eef4ff; color: #1c4fd0;
  display: flex; align-items: center; justify-content: center; font-weight: 600;
}
.me-txt { display: flex; flex-direction: column; min-width: 0; }
.me-txt span { font-size: 12px; color: #6b7280; overflow: hidden; text-overflow: ellipsis; }
.folder { text-align: left; display: flex; justify-content: space-between; align-items: center; }
.folder.on { background: #eef4ff; border-color: #8fb4f6; color: #1c4fd0; font-weight: 600; }
.badge {
  background: #e5484d; color: #fff; font-size: 11px; border-radius: 10px;
  padding: 1px 7px; font-weight: 600;
}
.search { display: flex; flex-direction: column; gap: 6px; }
.cb { font-size: 12px; color: #6b7280; display: flex; align-items: center; gap: 6px; }
.cb input { width: auto; }
.stat { margin-top: auto; font-size: 11px; color: #9aa1ac; word-break: break-all; }

.col-list { width: 350px; flex: none; background: #fff; border-right: 1px solid #e4e7ec; display: flex; flex-direction: column; position: relative; }
.list-head { padding: 12px 14px; border-bottom: 1px solid #eef0f3; display: flex; justify-content: space-between; align-items: baseline; }
.list-head span { font-size: 12px; color: #6b7280; }
.viewport { flex: 1; overflow: auto; position: relative; }
#spacer { width: 1px; }
#rows { position: absolute; top: 0; left: 0; right: 0; will-change: transform; }
.row { height: 56px; padding: 7px 12px; border-bottom: 1px solid #f2f4f6; cursor: pointer; overflow: hidden; }
.row:hover { background: #f8fafc; }
.row.on { background: #eef4ff; }
.row.unread .s::before { content: ""; display: inline-block; width: 6px; height: 6px; border-radius: 50%; background: #2f6fed; margin-right: 6px; vertical-align: middle; }
.row .s { font-weight: 500; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.row .m { font-size: 12px; color: #6b7280; display: flex; justify-content: space-between; gap: 8px; margin-top: 2px; }
.row .m .f { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.row .m .t { flex: none; }
.att-mark { color: #6b7280; }

.col-detail { flex: 1; background: #fff; overflow: auto; padding: 22px 26px; }
.col-detail h2 { margin: 0 0 6px; font-size: 19px; }
.meta { font-size: 13px; color: #6b7280; display: flex; flex-wrap: wrap; gap: 12px; margin-bottom: 14px; padding-bottom: 12px; border-bottom: 1px solid #eef0f3; }
.body { white-space: pre-wrap; word-break: break-word; }
.att-box { margin-top: 18px; border-top: 1px solid #eef0f3; padding-top: 12px; }
.att-box h3 { margin: 0 0 8px; font-size: 13px; color: #6b7280; font-weight: 600; }
.att-box a { display: inline-flex; align-items: center; gap: 6px; margin: 0 8px 8px 0; padding: 6px 12px; border: 1px solid #d8dce3; border-radius: 8px; text-decoration: none; color: #1f2328; font-size: 13px; }
.att-box a:hover { background: #f3f5f8; }
.detail-btns { margin-top: 18px; display: flex; gap: 8px; }
.empty { color: #9aa1ac; padding: 24px; text-align: center; font-size: 13px; }

.modal { position: absolute; inset: 0; background: rgba(20,22,26,.35); display: flex; align-items: center; justify-content: center; }
.modal-card { width: 560px; max-height: 90vh; overflow: auto; background: #fff; border-radius: 14px; padding: 20px; display: flex; flex-direction: column; gap: 10px; }
.modal-head { display: flex; justify-content: space-between; align-items: center; }
.modal-head .x { border: none; background: none; font-size: 20px; padding: 0 6px; }
.modal-foot { display: flex; gap: 8px; justify-content: flex-end; }
#c-body { min-height: 150px; resize: vertical; }
.attach-row { display: flex; align-items: center; gap: 10px; font-size: 12px; color: #6b7280; }
.file-btn { position: relative; overflow: hidden; display: inline-block; padding: 6px 12px; border: 1px solid #d8dce3; border-radius: 8px; cursor: pointer; color: #1f2328; }
.file-btn input { position: absolute; left: -999px; }
.hint { color: #9aa1ac; }
.att-list { list-style: none; margin: 0; padding: 0; display: flex; flex-direction: column; gap: 4px; }
.att-list li { font-size: 12px; color: #6b7280; display: flex; justify-content: space-between; gap: 8px; }

@media (max-width: 900px) {
  .col-folders { width: 160px; }
  .col-list { width: 260px; }
  .col-detail { padding: 16px 18px; }
}
@media (max-width: 640px) {
  .app { flex-direction: column; }
  .col-folders {
    width: 100%; flex: none; flex-direction: row; flex-wrap: wrap;
    align-items: center; gap: 6px 8px; padding: 8px 10px; overflow: visible;
  }
  .col-folders .me { flex: 1 1 100%; padding: 0 0 4px; }
  .col-folders .gap { display: none; }
  .col-folders .search { flex: 1 1 100%; }
  .col-folders .stat { display: none; }
  .folder { flex: 1 1 auto; }
  
  .col-list { width: 100%; flex: 1 1 45%; min-height: 0; border-right: none; border-bottom: 1px solid #e4e7ec; }
  .col-detail { flex: 1 1 55%; min-height: 0; padding: 14px 16px; }
  .modal-card { width: 94vw; }
}
)CSS";

inline constexpr const char* k_app_js = R"JS(
'use strict';

(function () {

var ROW = 56;
var OVER = 6;
var state = {
  box: 'inbox',
  items: [],
  sel: -1,
  searching: false,
  me: ''
};

function $(id) { return document.getElementById(id); }

function text(el, s) { el.textContent = s == null ? '' : String(s); }

function api(path, params, method) {
  var opt = { method: method || (params ? 'POST' : 'GET'), credentials: 'same-origin' };
  if (params) {
    opt.headers = { 'Content-Type': 'application/x-www-form-urlencoded;charset=utf-8' };
    var sp = new URLSearchParams();
    for (var k in params) { sp.append(k, params[k]); }
    opt.body = sp.toString();
  }
  return fetch(path, opt).then(function (res) {
    return res.text().then(function (t) {
      try { return JSON.parse(t); }
      catch (e) { return { ok: false, err: '服务器返回了非 JSON（HTTP ' + res.status + '）' }; }
    });
  });
}

function fmtSize(n) {
  n = Number(n) || 0;
  if (n < 1024) { return n + ' B'; }
  if (n < 1024 * 1024) { return (n / 1024).toFixed(1) + ' KB'; }
  return (n / 1048576).toFixed(2) + ' MB';
}

function fmtTime(ms) {
  ms = Number(ms) || 0;
  if (!ms) { return ''; }
  var d = new Date(ms), now = new Date();
  function p(x) { return (x < 10 ? '0' : '') + x; }
  var hm = p(d.getHours()) + ':' + p(d.getMinutes());
  if (d.toDateString() === now.toDateString()) { return hm; }
  return (d.getMonth() + 1) + '-' + p(d.getDate()) + ' ' + hm;
}

var mode = 'login';

function setMode(m) {
  mode = m;
  $('tab-login').classList.toggle('on', m === 'login');
  $('tab-reg').classList.toggle('on', m === 'register');
  $('f-nick').classList.toggle('hide', m !== 'register');
  $('f-submit').textContent = (m === 'login') ? '登录' : '注册';
  text($('f-msg'), '');
}

$('tab-login').onclick = function () { setMode('login'); };
$('tab-reg').onclick = function () { setMode('register'); };

$('login-form').onsubmit = function (ev) {
  ev.preventDefault();
  var name = $('f-name').value.trim();
  var pass = $('f-pass').value;
  if (!name || !pass) { text($('f-msg'), '用户名和密码都要填'); return; }

  var path = (mode === 'login') ? '/api/login' : '/api/register';
  var body = { name: name, pass: pass };
  if (mode === 'register') { body.nick = $('f-nick').value.trim(); }

  $('f-submit').disabled = true;
  text($('f-msg'), mode === 'login' ? '正在登录' : '正在登录');

  api(path, body).then(function (r) {
    $('f-submit').disabled = false;
    if (!r.ok) { text($('f-msg'), r.err || '失败'); return; }
    if (mode === 'register') {
      setMode('login');
      $('f-msg').classList.add('ok');
      text($('f-msg'), '注册成功，现在登录吧');
      return;
    }
    $('f-msg').classList.remove('ok');
    enterApp(r.user);
  }).catch(function (e) {
    $('f-submit').disabled = false;
    text($('f-msg'), '网络错误：' + e);
  });
};

function enterApp(user) {
  state.me = user || '';
  $('login').classList.add('hide');
  $('app').classList.remove('hide');
  text($('me-name'), state.me);
  var a = state.me.slice(0, 1).toUpperCase();
  text($('me-avatar'), a);
  loadBox('inbox');
}

$('btn-logout').onclick = function () {
  api('/api/logout', {}).then(function () {
    location.reload();
  });
};

var folderBtns = document.querySelectorAll('.folder');
Array.prototype.forEach.call(folderBtns, function (b) {
  b.onclick = function () {
    Array.prototype.forEach.call(folderBtns, function (x) { x.classList.remove('on'); });
    b.classList.add('on');
    state.searching = false;
    $('btn-clear').classList.add('hide');
    $('deep').checked = false;
    $('q').value = '';
    loadBox(b.getAttribute('data-box'));
  };
});

$('btn-refresh').onclick = function () {
  if (state.searching) { doSearch(); } else { loadBox(state.box); }
};

$('btn-search').onclick = doSearch;
$('q').onkeydown = function (e) { if (e.key === 'Enter') { doSearch(); } };
$('btn-clear').onclick = function () {
  state.searching = false;
  $('btn-clear').classList.add('hide');
  $('q').value = '';
  loadBox(state.box);
};

function loadBox(box) {
  state.box = box;
  text($('list-title'), box === 'sent' ? '已发送' : '收件箱');
  api('/api/inbox?box=' + encodeURIComponent(box) + '&limit=500', null, 'GET').then(function (r) {
    if (!r.ok) { text($('list-count'), r.err || ''); return; }
    if (r.box) { state.box = r.box; }
    state.items = r.items || [];
    state.sel = -1;
    setUnread(r.unread);
    renderList();
    text($('stat'), '已加载 ' + state.items.length + ' 封');
  });
}

function doSearch() {
  var q = $('q').value.trim();
  if (!q) { text($('stat'), '先在搜索框里填要搜的词'); return; }
  state.searching = true;
  $('btn-clear').classList.remove('hide');
  text($('list-title'), '搜索：' + q);
  var deep = $('deep').checked ? '1' : '0';
  api('/api/search?q=' + encodeURIComponent(q) + '&deep=' + deep, null, 'GET').then(function (r) {
    if (!r.ok) {
      state.searching = false;
      state.items = [];
      renderList();
      text($('list-empty'), r.err || '搜索失败');
      text($('stat'), '搜索失败：' + (r.err || ''));
      return;
    }
    state.items = r.hits || [];
    state.sel = -1;
    renderList();
    var msg = '收件箱+发件箱共 ' + r.total + ' 封，扫了 ' + r.scanned + ' 封，命中 ' + state.items.length + ' 封';
    if (r.limit && r.total > r.scanned) {
      msg += '（搜索上限 ' + r.limit + ' 封，更早的暂未搜索）';
    }
    if (r.deep && r.deep_limit && r.deep_fetched >= r.deep_limit && r.scanned > r.deep_fetched) {
      msg += '（其中后 ' + (r.scanned - r.deep_fetched) + ' 封只比了主题，没读正文）';
    }
    text($('stat'), msg);
  }).catch(function (e) {
    state.searching = false;
    state.items = [];
    renderList();
    text($('stat'), '搜索出错：' + e);
  });
}

function setUnread(n) {
  var b = $('unread-badge');
  n = Number(n) || 0;
  if (n > 0) { b.classList.remove('hide'); text(b, n); }
  else { b.classList.add('hide'); }
}

var viewport = $('viewport');
var spacer = $('spacer');
var rowsBox = $('rows');
var lastStart = -1;

function renderList() {
  var n = state.items.length;
  spacer.style.height = (n * ROW) + 'px';
  text($('list-empty'), state.searching ? '没有找到匹配的邮件' : '这里还没有邮件');
  $('list-empty').classList.toggle('hide', n > 0);
  text($('list-count'), n ? (n + ' 封') : '');
  lastStart = -1;
  paint();
}

function paint() {
  var n = state.items.length;
  var h = viewport.clientHeight || 400;
  var top = viewport.scrollTop || 0;

  var start = Math.floor(top / ROW) - OVER;
  if (start < 0) { start = 0; }
  var count = Math.ceil(h / ROW) + OVER * 2;
  var end = start + count;
  if (end > n) { end = n; }

  rowsBox.style.transform = 'translateY(' + (start * ROW) + 'px)';

  if (start === lastStart) { return; }
  lastStart = start;

  var html = document.createDocumentFragment();
  for (var i = start; i < end; i++) {
    var it = state.items[i];
    var d = document.createElement('div');
    d.className = 'row' + (it.read ? '' : ' unread') + (i === state.sel ? ' on' : '');
    d.setAttribute('data-i', i);

    var s = document.createElement('div');
    s.className = 's';
    s.textContent = (it.subject || '(无主题)');

    var m = document.createElement('div');
    m.className = 'm';
    var f = document.createElement('span');
    f.className = 'f';
    f.textContent = it.sent ? ('发给 ' + (it.to || '')) : (it.from || '');
    var t = document.createElement('span');
    t.className = 't';
    t.textContent = fmtTime(it.ts) + (it.att > 0 ? '  附件x' + it.att : '') + '  ' + fmtSize(it.size);
    m.appendChild(f);
    m.appendChild(t);

    d.appendChild(s);
    d.appendChild(m);
    html.appendChild(d);
  }
  rowsBox.textContent = '';
  rowsBox.appendChild(html);
}

viewport.onscroll = paint;

function rowClick(ev) {
  var el = ev.target;
  while (el && el !== rowsBox && !el.classList.contains('row')) { el = el.parentNode; }
  if (!el || el === rowsBox) { return; }
  openMail(Number(el.getAttribute('data-i')));
}
rowsBox.onclick = rowClick;

function openMail(i) {
  if (i < 0 || i >= state.items.length) { return; }
  state.sel = i;
  var it = state.items[i];

  api('/api/mail/' + encodeURIComponent(it.id), null, 'GET').then(function (r) {
    if (!r.ok) { detailError(r.err || '打不开'); return; }

    var d = $('detail');
    d.textContent = '';

    var h = document.createElement('h2');
    h.textContent = r.subject || '(无主题)';

    var meta = document.createElement('div');
    meta.className = 'meta';
    addMeta(meta, '发件人', r.from);
    addMeta(meta, '收件人', r.to);
    addMeta(meta, '时间', new Date(Number(r.ts)).toLocaleString());

    var body = document.createElement('div');
    body.className = 'body';
    body.textContent = r.body || '';

    d.appendChild(h);
    d.appendChild(meta);
    d.appendChild(body);

    if (r.atts && r.atts.length) {
      var box = document.createElement('div');
      box.className = 'att-box';
      var t = document.createElement('h3');
      t.textContent = '附件（' + r.atts.length + '）';
      box.appendChild(t);
      for (var k = 0; k < r.atts.length; k++) {
        var a = r.atts[k];
        var link = document.createElement('a');
        link.href = '/api/attach/' + encodeURIComponent(r.id) + '/' + a.idx;
        link.setAttribute('download', a.name || 'file');
        link.textContent = (a.name || 'file') + '  (' + fmtSize(a.size) + ')';
        box.appendChild(link);
      }
      d.appendChild(box);
    }

    var btns = document.createElement('div');
    btns.className = 'detail-btns';
    if (!r.sent) {
      var b1 = document.createElement('button');
      b1.textContent = r.read ? '标记未读' : '标记已读';
      b1.onclick = function () { markRead(r.id, !r.read); };
      btns.appendChild(b1);

      var b2 = document.createElement('button');
      b2.textContent = '删除（只从我的收件箱）';
      b2.onclick = function () { delMail(r.id); };
      btns.appendChild(b2);
    }
    d.appendChild(btns);

    if (!r.sent && !r.read) {
      api('/api/read', { id: r.id, read: '1' }).then(function () {
        it.read = true;
        paint();
        refreshUnread();
      });
    }
    paint();
  });
}

function addMeta(parent, k, v) {
  var s = document.createElement('span');
  s.textContent = k + '：' + (v || '');
  parent.appendChild(s);
}

function detailError(msg) {
  var d = $('detail');
  d.textContent = '';
  var e = document.createElement('div');
  e.className = 'empty';
  e.textContent = msg;
  d.appendChild(e);
}

function markRead(id, read) {
  api('/api/read', { id: id, read: read ? '1' : '0' }).then(function () {
    if (state.searching) { doSearch(); } else { loadBox(state.box); }
  });
}

function delMail(id) {
  api('/api/delete', { id: id }).then(function (r) {
    if (!r.ok) { alert(r.err || '删不掉'); return; }
    detailError('已删除（从你的收件箱里）');
    if (state.searching) { doSearch(); } else { loadBox(state.box); }
  });
}

function refreshUnread() {
  api('/api/unread', null, 'GET').then(function (r) {
    if (r.ok) { setUnread(r.unread); }
  });
}

var pending = [];

$('btn-compose').onclick = function () {
  pending = [];
  $('c-to').value = '';
  $('c-subject').value = '';
  $('c-body').value = '';
  $('c-atts').textContent = '';
  text($('c-msg'), '');
  $('compose').classList.remove('hide');
};
$('c-close').onclick = $('c-cancel').onclick = function () {
  $('compose').classList.add('hide');
};

$('c-file').onchange = function () {
  var files = Array.prototype.slice.call($('c-file').files || []);
  $('c-file').value = '';
  files.forEach(function (f) { uploadOne(f); });
};

function uploadOne(file) {
  var li = document.createElement('li');
  var nm = document.createElement('span');
  nm.textContent = file.name + '  (' + fmtSize(file.size) + ')';
  var st = document.createElement('span');
  st.textContent = '准备中…';
  li.appendChild(nm); li.appendChild(st);
  $('c-atts').appendChild(li);

  api('/api/attach/new', {
    name: file.name,
    mime: file.type || 'application/octet-stream',
    size: file.size
  }).then(function (r) {
    if (!r.ok) { st.textContent = '失败：' + (r.err || ''); return; }

    var aid = r.aid, slice = r.slice, chunk = 0, off = 0;

    function step() {
      if (off >= file.size) { return seal(); }
      var end = Math.min(off + slice, file.size);
      var blob = file.slice(off, end);
      fetch('/api/attach/put?aid=' + encodeURIComponent(aid) + '&chunk=' + chunk, {
        method: 'POST',
        credentials: 'same-origin',
        body: blob
      }).then(function (res) { return res.json(); }).then(function (j) {
        if (!j.ok) { st.textContent = '失败：' + (j.err || ''); return; }
        chunk = j.next;
        off = end;
        st.textContent = '已传 ' + Math.round(off * 100 / (file.size || 1)) + '%';
        step();
      }).catch(function (e) { st.textContent = '网络错：' + e; });
    }

    function seal() {
      api('/api/attach/seal', { aid: aid, size: file.size }).then(function (rr) {
        if (!rr.ok) { st.textContent = '封口失败：' + (rr.err || ''); return; }
        pending.push(aid);
        st.textContent = '已就绪';
      });
    }

    step();
  });
}

$('c-send').onclick = function () {
  var to = $('c-to').value.trim();
  if (!to) { text($('c-msg'), '收件人不能空'); return; }

  $('c-send').disabled = true;
  text($('c-msg'), '发送中…');
  $('c-msg').classList.remove('ok');

  api('/api/send', {
    to: to,
    subject: $('c-subject').value,
    body: $('c-body').value,
    atts: pending.join(',')
  }).then(function (r) {
    $('c-send').disabled = false;
    if (!r.ok) { text($('c-msg'), r.err || '发送失败'); return; }
    $('c-msg').classList.add('ok');
    text($('c-msg'), '已投递给 ' + r.delivered + ' 人');
    setTimeout(function () {
      $('compose').classList.add('hide');
      loadBox('sent');
    }, 600);
  }).catch(function (e) {
    $('c-send').disabled = false;
    text($('c-msg'), '网络错误：' + e);
  });
};

api('/api/me', null, 'GET').then(function (r) {
  if (r.ok) { enterApp(r.user); text($('me-nick'), r.nick || ''); }
}).catch(function () {});

})();
)JS";

}