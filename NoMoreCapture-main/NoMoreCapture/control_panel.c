#include "lilith_is_all_you_need.h"
#include "diag.h"
#include "guard.h"
#include "notify.h"
#include "safety.h"
#include "telemetry.h"
#include "update.h"

//int bitwise 说明如下
//至少16位，msvc下32位
//00000000000000000000000000000000
//      zyxwvutsrqponmlkjihgfedcba
//a:控制是不是开始了capture



enum {
	f_a = 0, // 捕获
	f_b = 1, // 是否是类名
	f_c = 2, // 是否是白名单模式
	f_d = 3, // 是否是透明模式
	f_e = 4, // 是否开启老板键
	f_f = 5, // 是否已经注册热键
	f_g = 6, // 是否开启保存
	f_h = 7
};

LRESULT CALLBACK pic_subclass_proc(HWND hwnd, UINT umsg, WPARAM wparam, LPARAM lparam){
	struct context* ptr_ctx = (struct context*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
	if(ptr_ctx == NULL){
		return DefWindowProcW(hwnd, umsg, wparam, lparam);
	}
	switch (umsg)
	{
		case WM_LBUTTONDOWN: {
			SetCapture(hwnd);
			CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_b);
			SendMessageW(hwnd, STM_SETIMAGE, (WPARAM)IMAGE_ICON, (LPARAM)ptr_ctx->panel_ctx.using_ico);
			SET_BIT(ptr_ctx->panel_ctx.bitwise, f_a);
			break;
		}
		case WM_MOUSEMOVE: {
			if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise,f_a) == 1) {
				SetCursor(ptr_ctx->panel_ctx.using_cur);
				POINT curr_pt;
				GetCursorPos(&curr_pt);
				HWND target_hwnd = WindowFromPoint(curr_pt);
				if (target_hwnd != NULL) {
					// 强制追溯顶级窗口
					target_hwnd = GetAncestor(target_hwnd, GA_ROOT);
				}
				
				if (target_hwnd != ptr_ctx->panel_ctx.target_window_hwnd &&
					target_hwnd != hwnd &&
					target_hwnd != GetParent(hwnd) && target_hwnd != NULL)
				{
					ptr_ctx->panel_ctx.target_window_hwnd = target_hwnd;
					WCHAR window_text[256] = { 0 };
					GetWindowTextW(target_hwnd, window_text, 256);
					if (window_text[0] == L'\0') {
						SET_BIT(ptr_ctx->panel_ctx.bitwise, f_b);
						GetClassNameW(target_hwnd, window_text, 256);
					}
					else {
						CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_b);
					}
					SetDlgItemTextW(GetParent(hwnd), IDC_WHITELIST_INPUT_BOX, window_text);
				}
			}
			break;
		}
		case WM_LBUTTONUP: {
			if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_a) == 1) {
				SetCursor(ptr_ctx->panel_ctx.normal_cur);
				ReleaseCapture();
				SendMessageW(hwnd, STM_SETIMAGE, (WPARAM)IMAGE_ICON, (LPARAM)ptr_ctx->panel_ctx.pending_ico);
				CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_a);
			}
			break;
		}
		case WM_CAPTURECHANGED: {
			if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_a) == 1) {
				SetCursor(ptr_ctx->panel_ctx.normal_cur);
				SendMessageW(hwnd, STM_SETIMAGE, (WPARAM)IMAGE_ICON, (LPARAM)ptr_ctx->panel_ctx.pending_ico);
				CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_a);
			}
			break;
		}
	}
	if(hwnd != 0)
		return CallWindowProcW(ptr_ctx->panel_ctx.prev_picture_box_proc, hwnd, umsg, wparam, lparam);
	return 0;
}

DWORD WINAPI apply_inject_worker_thread(LPVOID lpParam) {
	struct inject_task* task = (struct inject_task*)lpParam;
	if (task == NULL) return 0;

	if (task->remove_global) {
		EnumWindows(enum_windows_proc_remove, (LPARAM)task->main_ctx);
	}
	else {
		for (int i = 0; i < task->remove_count; i++) {
			if (task->hwnd_to_remove[i] != NULL) {
				remove_anti_capture(task->hwnd_to_remove[i], task->main_ctx);
			}
		}
	}
	/* 记账交给 guard：白名单按进程存，之后新窗口/进程重启都由它自动重绑 */
	guard_clear_entries(task->main_ctx);
	if (task->is_global_mode) {
		guard_sync_saved_entries(task->main_ctx, true);
		guard_arm(task->main_ctx, true);
	}
	else {
		for (int i = 0; i < task->add_count; i++) {
			if (task->hwnd_to_add[i] != NULL) {
				guard_add_entry(task->main_ctx, task->hwnd_to_add[i]);
			}
		}
		guard_sync_saved_entries(task->main_ctx, false);
		guard_arm(task->main_ctx, true);
	}
	guard_flush(task->main_ctx, 20000);   /* 首轮下发做完再放开按钮 */
	PostMessageW(task->main_ctx->panel_ctx.panel_hwnd, WM_INJECT_FINISHED, 0, 0);
	free(task);
	return 0;
}

/* 动态创建新版面板控件，避免改 UTF-16 .rc 的布局细节；面板加高到 375 */
static void create_extra_controls(HWND hwnd, struct context* ctx) {
	HFONT font = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
	struct ctl {
		DWORD ex; const wchar_t* cls; const wchar_t* text; DWORD style;
		int x, y, w, h; int id;
	};
	struct ctl ctls[] = {
		{ 0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT, 14, 216, 302, 52, IDC_PROTECT_STATUS },
		{ 0, L"BUTTON", L"开机自启动", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 14, 274, 140, 16, IDC_AUTOSTART },
		{ 0, L"BUTTON", L"保护时防止睡眠/息屏", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 160, 274, 160, 16, IDC_PREVENT_SLEEP },
		{ 0, L"BUTTON", L"启动时恢复上次保护", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 14, 294, 180, 16, IDC_AUTO_RESTORE },
		{ 0, L"STATIC", L"版本 v" JYB_VERSION_WSTR, WS_CHILD | WS_VISIBLE | SS_LEFT, 206, 295, 112, 16, IDC_VERSION_TEXT },
		{ 0, L"STATIC", L"自动上传诊断包间隔(分钟，0=关闭):", WS_CHILD | WS_VISIBLE | SS_LEFT, 14, 318, 205, 16, 0 },
		{ 0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL, 224, 315, 50, 19, IDC_DIAG_INTERVAL },
		{ 0, L"BUTTON", L"检查更新", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 14, 342, 100, 22, IDC_CHECK_UPDATE },
		{ 0, L"BUTTON", L"立即上传诊断包", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 120, 342, 120, 22, ID_DIAG_UPLOAD_NOW },
	};
	SetWindowPos(hwnd, NULL, 0, 0, 330, 374, SWP_NOMOVE | SWP_NOZORDER);
	for (int i = 0; i < (int)(sizeof(ctls) / sizeof(ctls[0])); i++) {
		HWND h = CreateWindowExW(ctls[i].ex, ctls[i].cls, ctls[i].text, ctls[i].style,
			ctls[i].x, ctls[i].y, ctls[i].w, ctls[i].h,
			hwnd, ctls[i].id ? (HMENU)(INT_PTR)ctls[i].id : NULL,
			GetModuleHandleW(NULL), NULL);
		if (h != NULL && font != NULL) {
			SendMessageW(h, WM_SETFONT, (WPARAM)font, TRUE);
		}
	}
	if (ctx != NULL) {
		CheckDlgButton(hwnd, IDC_AUTOSTART, ctx->autostart ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(hwnd, IDC_PREVENT_SLEEP, ctx->prevent_sleep ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(hwnd, IDC_AUTO_RESTORE, ctx->auto_restore ? BST_CHECKED : BST_UNCHECKED);
		SetDlgItemInt(hwnd, IDC_DIAG_INTERVAL, (UINT)ctx->diag_interval_min, FALSE);
	}
}

INT_PTR CALLBACK dlg_proc(HWND hwnd, UINT umsg, WPARAM wparam, LPARAM lparam) {
	switch (umsg) {
	case WM_INITDIALOG: {
		//初始化
		struct context* ptr_ctx = (struct context*)lparam;
		if (ptr_ctx != NULL) {
			SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)ptr_ctx);
			HMODULE curr_module = GetModuleHandleW(NULL);
			if (curr_module == NULL) {
				return (INT_PTR)FALSE;
			}
			ptr_ctx->panel_ctx.pending_ico = LoadIconW(curr_module, MAKEINTRESOURCEW(IDI_ICON_PENDING));
			ptr_ctx->panel_ctx.using_ico = LoadIconW(curr_module, MAKEINTRESOURCEW(IDI_ICON_USING));
			ptr_ctx->panel_ctx.normal_cur = LoadCursorW(NULL, MAKEINTRESOURCEW(IDC_ARROW));
			ptr_ctx->panel_ctx.using_cur = LoadCursorW(curr_module, MAKEINTRESOURCEW(IDC_CURSOR_USING));
			if (ptr_ctx->panel_ctx.pending_ico == NULL || ptr_ctx->panel_ctx.using_ico == NULL) {
				return (INT_PTR)FALSE;
			}
			if (ptr_ctx->panel_ctx.normal_cur == NULL || ptr_ctx->panel_ctx.using_cur == NULL) {
				return (INT_PTR)FALSE;
			}
			HWND picture_box_handle = GetDlgItem(hwnd, IDC_FIND_BOX);
			if (picture_box_handle == NULL) {
				return (INT_PTR)FALSE;
			}
			// 从配置文件恢复界面状态
			CheckDlgButton(hwnd, IDC_WHITELIST_RAD, CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_c) != 0 ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(hwnd, IDC_ALL_WINDOW, CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_c) != 0 ? BST_UNCHECKED : BST_CHECKED);
			CheckDlgButton(hwnd, IDC_TRANSPARENT_RAD, CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_d) != 0 ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(hwnd, IDC_BLACK_RAD, CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_d) != 0 ? BST_UNCHECKED : BST_CHECKED);
			CheckDlgButton(hwnd, IDC_ENABLE_BOSS_KEY, CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_e) != 0 ? BST_CHECKED : BST_UNCHECKED);
			SendDlgItemMessageW(hwnd, IDC_HOTKEY_BOSS, HKM_SETHOTKEY, ptr_ctx->panel_ctx.hotkey, 0);
			SetDlgItemTextW(hwnd, IDC_BG_PATH, ptr_ctx->background_path);
			SetDlgItemInt(hwnd, IDC_BG_SCALE, ptr_ctx->scale_percent, FALSE);
			SendDlgItemMessageW(hwnd, IDC_FIND_BOX, STM_SETIMAGE, (WPARAM)IMAGE_ICON, (LPARAM)ptr_ctx->panel_ctx.pending_ico);
			SetWindowLongPtrW(picture_box_handle, GWLP_USERDATA, (LONG_PTR)ptr_ctx);
			ptr_ctx->panel_ctx.prev_picture_box_proc = (WNDPROC)SetWindowLongPtr(picture_box_handle, GWLP_WNDPROC, (LONG_PTR)pic_subclass_proc);
			create_extra_controls(hwnd, ptr_ctx);
		}
		return (INT_PTR)TRUE;
		break;
	}
	case WM_COMMAND: {
		struct context* ptr_ctx = (struct context*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
		if (ptr_ctx == NULL) {
			return (INT_PTR)FALSE;
		}
		switch (LOWORD(wparam)) {
		case IDC_ADD_MANUAL: {
			
			if (IsWindow(ptr_ctx->panel_ctx.target_window_hwnd)) {
				wchar_t text_window[256] = { 0 };
				if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_b) == 1) { // 类名
					GetClassNameW(ptr_ctx->panel_ctx.target_window_hwnd, text_window, 256);
				}
				else {
					GetWindowTextW(ptr_ctx->panel_ctx.target_window_hwnd,text_window,256);
				}
				HWND list_box_handle = GetDlgItem(hwnd, IDC_WHITELIST_LIST);
				if (list_box_handle == NULL) {
					return (INT_PTR)FALSE;
				}
				bool is_exist = false;
				LRESULT cnt_elems = SendMessageW(list_box_handle, LB_GETCOUNT, 0, 0);
				for (int i = 0; i < cnt_elems; i++) {
					HWND curr_hwnd = (HWND)SendMessageW(list_box_handle, LB_GETITEMDATA, i, 0);
					if (ptr_ctx->panel_ctx.target_window_hwnd == curr_hwnd) {
						is_exist = true;
						break;
					}
				}
				if (is_exist == false) {
					LRESULT idx = SendMessageW(list_box_handle, LB_ADDSTRING, 0, (LPARAM)text_window);
					if (idx != LB_ERR) {
						SendMessageW(list_box_handle, LB_SETITEMDATA, idx, (LPARAM)ptr_ctx->panel_ctx.target_window_hwnd);
					}
				}
			}
			break;
		}
		case IDC_REMOVE_MANUAL: {
			HWND list_box_handle = GetDlgItem(hwnd, IDC_WHITELIST_LIST);
			if (list_box_handle == NULL) {
				return (INT_PTR)FALSE;
			}
			LRESULT sel_idx = SendMessageW(list_box_handle, LB_GETCURSEL, 0, 0);
			if (sel_idx != LB_ERR) {
				SendMessage(list_box_handle, LB_DELETESTRING, sel_idx, 0);
			}
			break;
		}
		case IDC_APPLY_CHANGE: {
			if (ptr_ctx == NULL) {
				return (INT_PTR)FALSE;
			}
			if (ptr_ctx->panel_ctx.is_boss_key_hidden) {
				ptr_ctx->panel_ctx.is_boss_key_hidden = false;
				if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_c) != 0) { // 如果旧状态是白名单
					int n_entry = guard_count(ptr_ctx);
					for (int i = 0; i < n_entry; i++) {
						HWND target_hwnd = guard_hwnd_at(ptr_ctx, i);
						if (target_hwnd != NULL && IsWindow(target_hwnd)) {
							ShowWindow(target_hwnd, SW_SHOW);
						}
					}
				}
			}
			bool old_was_global = (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_c) == 0);
			if (IsDlgButtonChecked(hwnd, IDC_WHITELIST_RAD) == BST_CHECKED) {
				SET_BIT(ptr_ctx->panel_ctx.bitwise, f_c); // 白名单
			}
			else {
				CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_c);
			}
			if (IsDlgButtonChecked(hwnd, IDC_TRANSPARENT_RAD) == BST_CHECKED) {
				SET_BIT(ptr_ctx->panel_ctx.bitwise, f_d); // 穿透
			}
			else {
				CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_d);
			}
			if (IsDlgButtonChecked(hwnd, IDC_ENABLE_BOSS_KEY) == BST_CHECKED) {
				SET_BIT(ptr_ctx->panel_ctx.bitwise, f_e); // 老板键
				//处理热键
				HWND hwnd_hot_key = GetDlgItem(hwnd, IDC_HOTKEY_BOSS);
				if (hwnd_hot_key == NULL) {
					return FALSE;
				}
				LRESULT result = SendMessageW(hwnd_hot_key, HKM_GETHOTKEY, 0, 0);
				ptr_ctx->panel_ctx.hotkey = LOWORD(result); // 低16
				ptr_ctx->panel_ctx.virtual_code = LOBYTE(result); // 虚拟键码
				ptr_ctx->panel_ctx.modifiers = HIBYTE(result); // 修饰
				if (ptr_ctx->panel_ctx.virtual_code == VK_F12) {
					if (ptr_ctx->panel_ctx.modifiers == 0 || ptr_ctx->panel_ctx.modifiers == HOTKEYF_SHIFT) {
						MessageBox(hwnd, L"F12和Shift+F12系统保留，无法注册", L"JiYuBlind", MB_SYSTEMMODAL | MB_ICONWARNING);
						return FALSE; // 不往下执行逻辑
					}
				}
				// Ctrl+F12 等组合可正常注册，继续往下执行
				if (ptr_ctx->panel_ctx.virtual_code == 0 && ptr_ctx->panel_ctx.modifiers == 0) {
					MessageBox(hwnd, L"没有设置热键，默认关闭老板键", L"JiYuBlind", MB_SYSTEMMODAL | MB_ICONWARNING);
					CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_e);
					if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_f) == 1) { // 之前设置了
						CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_f);
						UnregisterHotKey(ptr_ctx->window_hwnd, HOTKEY_ID);
					}
				}
				BYTE mod = ptr_ctx->panel_ctx.modifiers;
				UINT mod_reg = 0;
				if (mod & HOTKEYF_ALT) {
					mod_reg |= MOD_ALT;
				}
				if (mod & HOTKEYF_CONTROL) {
					mod_reg |= MOD_CONTROL;
				}
				if (mod & HOTKEYF_SHIFT) {
					mod_reg |= MOD_SHIFT;
				}
				if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_f) == 1){ // 先卸载
					CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_f);
					UnregisterHotKey(ptr_ctx->window_hwnd, HOTKEY_ID);
				}
				if (RegisterHotKey(ptr_ctx->window_hwnd, HOTKEY_ID, mod_reg, ptr_ctx->panel_ctx.virtual_code)) {
					SET_BIT(ptr_ctx->panel_ctx.bitwise, f_f); // 设置了热键
				}
				ptr_ctx->panel_ctx.mod_reg = mod_reg;
			}
			else {
				CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_e);
			}

			if (IsDlgButtonChecked(hwnd, IDC_SAVE_CFG) == BST_CHECKED) {
				SET_BIT(ptr_ctx->panel_ctx.bitwise, f_h); // 开启保存
			}
			else {
				CLEAR_BIT(ptr_ctx->panel_ctx.bitwise, f_h);
			}

			/* 新版保险/提醒设置（动态控件） */
			ptr_ctx->autostart = IsDlgButtonChecked(hwnd, IDC_AUTOSTART) == BST_CHECKED ? 1 : 0;
			ptr_ctx->prevent_sleep = IsDlgButtonChecked(hwnd, IDC_PREVENT_SLEEP) == BST_CHECKED ? 1 : 0;
			ptr_ctx->auto_restore = IsDlgButtonChecked(hwnd, IDC_AUTO_RESTORE) == BST_CHECKED ? 1 : 0;
			{
				BOOL translated_diag = FALSE;
				int diag_min = (int)GetDlgItemInt(hwnd, IDC_DIAG_INTERVAL, &translated_diag, FALSE);
				if (!translated_diag) diag_min = 120;
				if (diag_min < 0) diag_min = 0;
				if (diag_min > 0 && diag_min < 5) diag_min = 5;
				if (diag_min > 1440) diag_min = 1440;
				ptr_ctx->diag_interval_min = diag_min;
				SetDlgItemInt(hwnd, IDC_DIAG_INTERVAL, (UINT)diag_min, FALSE);
			}
			safety_autostart_apply(ptr_ctx, ptr_ctx->autostart != 0);
			safety_update_power(ptr_ctx);
			diag_reschedule(ptr_ctx);
			config_save(ptr_ctx); // 新设置立即持久化（含旧保存开关语义）
			HWND dlg_hwnd = ptr_ctx->panel_ctx.panel_hwnd;
			HWND list_box_handle = GetDlgItem(dlg_hwnd, IDC_WHITELIST_LIST);
			if (list_box_handle == NULL) {
				return (INT_PTR)FALSE;
			}
			LRESULT cnt_elems = SendMessageW(list_box_handle, LB_GETCOUNT, 0, 0);
			if (cnt_elems > 128) {
				MessageBoxW(hwnd, L"超过了白名单最大上限（128)", L"JiYuBlind", MB_SYSTEMMODAL | MB_ICONWARNING);
				return (INT_PTR)FALSE;
			}
			if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_c) != 0 && cnt_elems == 0) {
				if (MessageBoxW(hwnd,
					L"当前是白名单模式但白名单为空。\n应用后不会保护任何窗口，确定继续吗？",
					L"JiYuBlind - 确认", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SYSTEMMODAL) != IDYES) {
					return (INT_PTR)FALSE;
				}
			}

			// 动态分配任务结构体（防止线程跑的时候栈内存失效）
			struct inject_task* task = (struct inject_task*)malloc(sizeof(struct inject_task));
			if (task == 0) {
				MessageBoxW(hwnd, L"内存不足，无法应用设置", L"JiYuBlind", MB_SYSTEMMODAL | MB_ICONWARNING);
				return (INT_PTR)FALSE;
			}
			memset(task, 0, sizeof(struct inject_task));
			task->main_ctx = ptr_ctx;
			if (old_was_global) {
				task->remove_global = true; // 告诉线程：去全局卸载
			}
			else {
				int n_entry = guard_count(ptr_ctx);
				task->remove_global = false;
				for (int i = 0; i < n_entry && task->remove_count < 256; i++) {
					HWND target_hwnd = guard_hwnd_at(ptr_ctx, i);
					if (target_hwnd != NULL) {
						task->hwnd_to_remove[task->remove_count++] = target_hwnd;
					}
				}
			}

			if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_c) != 0) {
				// 白名单模式
				task->is_global_mode = false;
				for (int i = 0; i < cnt_elems && task->add_count < 256; i++) {
					HWND curr_hwnd = (HWND)SendMessageW(list_box_handle, LB_GETITEMDATA, i, 0);
					task->hwnd_to_add[task->add_count++] = curr_hwnd;
				}
			}
			else {
				// 全局模式
				task->is_global_mode = true;
			}

			/* 校验和任务准备都完成后再禁用按钮；任何早退都不能把界面留在禁用状态 */
			EnableWindow(GetDlgItem(hwnd, IDC_APPLY_CHANGE), FALSE);
			EnableWindow(GetDlgItem(hwnd, IDC_ADD_MANUAL), FALSE);
			EnableWindow(GetDlgItem(hwnd, IDC_REMOVE_MANUAL), FALSE);

			// 启动后台线程执行注入
			HANDLE hThread = CreateThread(NULL, 0, apply_inject_worker_thread, task, 0, NULL);
			if (hThread) {
				if (ptr_ctx->panel_ctx.apply_thread != NULL) {
					CloseHandle(ptr_ctx->panel_ctx.apply_thread);
				}
				ptr_ctx->panel_ctx.apply_thread = hThread;
			}
			else {
				free(task);
				EnableWindow(GetDlgItem(hwnd, IDC_APPLY_CHANGE), TRUE);
				EnableWindow(GetDlgItem(hwnd, IDC_ADD_MANUAL), TRUE);
				EnableWindow(GetDlgItem(hwnd, IDC_REMOVE_MANUAL), TRUE);
			}
			break;
		}
		case IDC_CHECK_UPDATE: {
			if (ptr_ctx != NULL) {
				update_trigger_check(ptr_ctx);
				notify_balloon_async(ptr_ctx, L"JiYuBlind", L"正在检查更新…", NIIF_INFO);
			}
			break;
		}
		case ID_DIAG_UPLOAD_NOW: {
			if (ptr_ctx != NULL) {
				diag_trigger_now(ptr_ctx);
				notify_balloon_async(ptr_ctx, L"JiYuBlind", L"正在上传诊断包…", NIIF_INFO);
			}
			break;
		}
		case IDC_BG_CHOOSE: {
			OPENFILENAMEW ofn = { 0 };
			wchar_t file[MAX_PATH] = { 0 };
			ofn.lStructSize = sizeof(ofn);
			ofn.hwndOwner = hwnd;
			ofn.lpstrFilter = L"图片文件\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tga\0所有文件\0*.*\0";
			ofn.lpstrFile = file;
			ofn.nMaxFile = MAX_PATH;
			ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
			if (GetOpenFileNameW(&ofn)) {
				StringCchCopyW(ptr_ctx->background_path, MAX_PATH, file);
				SetDlgItemTextW(hwnd, IDC_BG_PATH, ptr_ctx->background_path);
			}
			break;
		}
		case IDC_BG_APPLY: {
			wchar_t path[MAX_PATH] = { 0 };
			GetDlgItemTextW(hwnd, IDC_BG_PATH, path, MAX_PATH);
			BOOL translated = FALSE;
			int scale = (int)GetDlgItemInt(hwnd, IDC_BG_SCALE, &translated, FALSE);
			if (!translated || scale < 5 || scale > 1000) {
				scale = 100;
			}
			StringCchCopyW(ptr_ctx->background_path, MAX_PATH, path);
			ptr_ctx->scale_percent = scale;
			bool ok = rebuild_background(ptr_ctx);
			SetDlgItemTextW(hwnd, IDC_BG_PATH, ptr_ctx->background_path);
			SetDlgItemInt(hwnd, IDC_BG_SCALE, ptr_ctx->scale_percent, FALSE);
			if (!ok) {
				MessageBoxW(hwnd, L"应用背景失败", L"JiYuBlind", MB_SYSTEMMODAL | MB_ICONWARNING);
			}
			if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_h) == 1) {
				config_save(ptr_ctx);
			}
			break;
		}
		case IDC_BG_PREVIEW: {
			wchar_t path[MAX_PATH] = { 0 };
			GetDlgItemTextW(hwnd, IDC_BG_PATH, path, MAX_PATH);
			BOOL translated = FALSE;
			int scale = (int)GetDlgItemInt(hwnd, IDC_BG_SCALE, &translated, FALSE);
			if (!translated || scale < 5 || scale > 1000) {
				scale = 100;
			}
			show_preview_window(path, scale);
			break;
		}
		}
		return (INT_PTR)TRUE;
	}
	case WM_INJECT_FINISHED: {
		EnableWindow(GetDlgItem(hwnd, IDC_APPLY_CHANGE), TRUE);
		EnableWindow(GetDlgItem(hwnd, IDC_ADD_MANUAL), TRUE);
		EnableWindow(GetDlgItem(hwnd, IDC_REMOVE_MANUAL), TRUE);
		{
			struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
			if (ptr_ctx != NULL) {
				notify_refresh_status_async(ptr_ctx);
			}
		}
		return (INT_PTR)TRUE;
	}
	case WM_CLOSE: {
		ShowWindow(hwnd, SW_HIDE);
		return (INT_PTR)TRUE; // 说明处理完了
	}
	case WM_DESTROY: {
		struct context* ptr_ctx = (struct context*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
		if (ptr_ctx != NULL) {
			guard_remove_all(ptr_ctx);
			if (CHECK_BIT(ptr_ctx->panel_ctx.bitwise, f_f) == 1) {
				UnregisterHotKey(ptr_ctx->window_hwnd, HOTKEY_ID);
			}
		}
		PostQuitMessage(0);
		break;
	}
	}
	return (INT_PTR)FALSE;
}