package com.virtualapplications.play;

import android.content.Context;
import android.content.SharedPreferences;
import android.view.KeyEvent;

import androidx.preference.PreferenceManager;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Stores and resolves customizable USB/Bluetooth gamepad & keyboard button mappings for Android.
 *
 * Input code encoding:
 *   0   = Unbound
 *  >0   = Android KeyEvent.KEYCODE_* (digital buttons, D-pad, keyboard keys)
 *  -1   = Unified L2 / LT trigger (matches both KEYCODE_BUTTON_L2 and AXIS_LTRIGGER / AXIS_BRAKE)
 *  -2   = Unified R2 / RT trigger (matches both KEYCODE_BUTTON_R2 and AXIS_RTRIGGER / AXIS_GAS)
 */
public class GamepadMappingManager
{
	public static final int INPUT_UNBOUND = 0;
	public static final int INPUT_L2 = -1;
	public static final int INPUT_R2 = -2;

	public static final String PREF_LEFT_STICK_AS_DPAD = "input.android.left_stick_as_dpad";
	public static final String PREF_AUTOHIDE_VIRTUAL_PAD = "input.android.autohide_virtual_pad";

	public enum Category
	{
		MOVEMENT,
		ACTIONS,
		COMBOS
	}

	public enum Action
	{
		DPAD_UP("input.android.map.dpad_up", "D-Pad Up", Category.MOVEMENT,
				KeyEvent.KEYCODE_DPAD_UP, new int[]{ InputManagerConstants.BUTTON_UP }),
		DPAD_DOWN("input.android.map.dpad_down", "D-Pad Down", Category.MOVEMENT,
				KeyEvent.KEYCODE_DPAD_DOWN, new int[]{ InputManagerConstants.BUTTON_DOWN }),
		DPAD_LEFT("input.android.map.dpad_left", "D-Pad Left", Category.MOVEMENT,
				KeyEvent.KEYCODE_DPAD_LEFT, new int[]{ InputManagerConstants.BUTTON_LEFT }),
		DPAD_RIGHT("input.android.map.dpad_right", "D-Pad Right", Category.MOVEMENT,
				KeyEvent.KEYCODE_DPAD_RIGHT, new int[]{ InputManagerConstants.BUTTON_RIGHT }),

		// Logical targets match InputManager.cpp's GSD mapping:
		//   BUTTON_SQUARE   -> Btn 1 (Shoot)
		//   BUTTON_TRIANGLE -> Btn 2 (Melee)
		//   BUTTON_CROSS    -> Btn 3 (Jump / Boost)
		//   BUTTON_CIRCLE   -> Btn 4 (Target Lock)
		BUTTON_1("input.android.map.btn1", "Button 1 (Shoot)", Category.ACTIONS,
				KeyEvent.KEYCODE_BUTTON_X, new int[]{ InputManagerConstants.BUTTON_SQUARE }),
		BUTTON_2("input.android.map.btn2", "Button 2 (Melee)", Category.ACTIONS,
				KeyEvent.KEYCODE_BUTTON_Y, new int[]{ InputManagerConstants.BUTTON_TRIANGLE }),
		BUTTON_3("input.android.map.btn3", "Button 3 (Jump / Boost)", Category.ACTIONS,
				KeyEvent.KEYCODE_BUTTON_A, new int[]{ InputManagerConstants.BUTTON_CROSS }),
		BUTTON_4("input.android.map.btn4", "Button 4 (Target Lock)", Category.ACTIONS,
				KeyEvent.KEYCODE_BUTTON_B, new int[]{ InputManagerConstants.BUTTON_CIRCLE }),
		START("input.android.map.start", "Start", Category.ACTIONS,
				KeyEvent.KEYCODE_BUTTON_START, new int[]{ InputManagerConstants.BUTTON_START }),
		SELECT("input.android.map.select", "Select / Coin", Category.ACTIONS,
				KeyEvent.KEYCODE_BUTTON_SELECT, new int[]{ InputManagerConstants.BUTTON_SELECT }),

		COMBO_1_2("input.android.map.combo_1_2", "Button 1 + 2 (Sub)", Category.COMBOS,
				KeyEvent.KEYCODE_BUTTON_R1, new int[]{
						InputManagerConstants.BUTTON_SQUARE,
						InputManagerConstants.BUTTON_TRIANGLE }),
		COMBO_1_3("input.android.map.combo_1_3", "Button 1 + 3 (Sp. Shoot)", Category.COMBOS,
				INPUT_L2, new int[]{
						InputManagerConstants.BUTTON_SQUARE,
						InputManagerConstants.BUTTON_CROSS }),
		COMBO_2_3("input.android.map.combo_2_3", "Button 2 + 3 (Sp. Melee)", Category.COMBOS,
				INPUT_R2, new int[]{
						InputManagerConstants.BUTTON_TRIANGLE,
						InputManagerConstants.BUTTON_CROSS }),
		COMBO_1_2_3("input.android.map.combo_1_2_3", "Button 1 + 2 + 3 (Burst)", Category.COMBOS,
				INPUT_UNBOUND, new int[]{
						InputManagerConstants.BUTTON_SQUARE,
						InputManagerConstants.BUTTON_TRIANGLE,
						InputManagerConstants.BUTTON_CROSS }),
		COMBO_1_4("input.android.map.combo_1_4", "Button 1 + 4", Category.COMBOS,
				INPUT_UNBOUND, new int[]{
						InputManagerConstants.BUTTON_SQUARE,
						InputManagerConstants.BUTTON_CIRCLE }),
		COMBO_2_4("input.android.map.combo_2_4", "Button 2 + 4", Category.COMBOS,
				INPUT_UNBOUND, new int[]{
						InputManagerConstants.BUTTON_TRIANGLE,
						InputManagerConstants.BUTTON_CIRCLE }),
		COMBO_3_4("input.android.map.combo_3_4", "Button 3 + 4", Category.COMBOS,
				INPUT_UNBOUND, new int[]{
						InputManagerConstants.BUTTON_CROSS,
						InputManagerConstants.BUTTON_CIRCLE });

		public final String prefKey;
		public final String label;
		public final Category category;
		public final int defaultInputCode;
		public final int[] logicalButtons;

		Action(String prefKey, String label, Category category, int defaultInputCode, int[] logicalButtons)
		{
			this.prefKey = prefKey;
			this.label = label;
			this.category = category;
			this.defaultInputCode = defaultInputCode;
			this.logicalButtons = logicalButtons;
		}
	}

	/**
	 * Normalizes a raw KeyEvent keyCode so controllers that emit digital KEYCODE_BUTTON_L2/R2
	 * and controllers that emit analog AXIS_LTRIGGER/AXIS_RTRIGGER share one unified code.
	 */
	public static int normalizeKeyCode(int keyCode)
	{
		if(keyCode == KeyEvent.KEYCODE_BUTTON_L2) return INPUT_L2;
		if(keyCode == KeyEvent.KEYCODE_BUTTON_R2) return INPUT_R2;
		return keyCode;
	}

	public static boolean isIgnorableKeyCode(int keyCode)
	{
		switch(keyCode)
		{
		case KeyEvent.KEYCODE_UNKNOWN:
		case KeyEvent.KEYCODE_HOME:
		case KeyEvent.KEYCODE_VOLUME_UP:
		case KeyEvent.KEYCODE_VOLUME_DOWN:
		case KeyEvent.KEYCODE_VOLUME_MUTE:
		case KeyEvent.KEYCODE_POWER:
		case KeyEvent.KEYCODE_APP_SWITCH:
		case KeyEvent.KEYCODE_CAMERA:
		case KeyEvent.KEYCODE_CALL:
		case KeyEvent.KEYCODE_ENDCALL:
		case KeyEvent.KEYCODE_HEADSETHOOK:
		case KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE:
			return true;
		default:
			return false;
		}
	}

	public static int getBinding(Context context, Action action)
	{
		SharedPreferences prefs = PreferenceManager.getDefaultSharedPreferences(context);
		return prefs.getInt(action.prefKey, action.defaultInputCode);
	}

	/**
	 * Assigns inputCode to action. If another action already used the same non-zero inputCode,
	 * clears it from that action and returns the displaced Action (or null if none).
	 */
	public static Action setBinding(Context context, Action action, int inputCode)
	{
		SharedPreferences prefs = PreferenceManager.getDefaultSharedPreferences(context);
		SharedPreferences.Editor editor = prefs.edit();
		Action displaced = null;
		if(inputCode != INPUT_UNBOUND)
		{
			for(Action other : Action.values())
			{
				if(other != action && prefs.getInt(other.prefKey, other.defaultInputCode) == inputCode)
				{
					editor.putInt(other.prefKey, INPUT_UNBOUND);
					displaced = other;
				}
			}
		}
		editor.putInt(action.prefKey, inputCode);
		editor.apply();
		return displaced;
	}

	public static void resetToDefaults(Context context)
	{
		SharedPreferences prefs = PreferenceManager.getDefaultSharedPreferences(context);
		SharedPreferences.Editor editor = prefs.edit();
		for(Action action : Action.values())
		{
			editor.putInt(action.prefKey, action.defaultInputCode);
		}
		editor.putBoolean(PREF_LEFT_STICK_AS_DPAD, true);
		editor.putBoolean(PREF_AUTOHIDE_VIRTUAL_PAD, true);
		editor.apply();
	}

	public static boolean isLeftStickAsDpadEnabled(Context context)
	{
		return PreferenceManager.getDefaultSharedPreferences(context)
				.getBoolean(PREF_LEFT_STICK_AS_DPAD, true);
	}

	public static boolean isAutoHideVirtualPadEnabled(Context context)
	{
		return PreferenceManager.getDefaultSharedPreferences(context)
				.getBoolean(PREF_AUTOHIDE_VIRTUAL_PAD, true);
	}

	/**
	 * Builds a fast lookup table from normalized inputCode -> list of bound Actions.
	 */
	public static Map<Integer, List<Action>> loadInputMap(Context context)
	{
		SharedPreferences prefs = PreferenceManager.getDefaultSharedPreferences(context);
		Map<Integer, List<Action>> map = new HashMap<>();
		for(Action action : Action.values())
		{
			int code = prefs.getInt(action.prefKey, action.defaultInputCode);
			if(code == INPUT_UNBOUND) continue;
			List<Action> list = map.get(code);
			if(list == null)
			{
				list = new ArrayList<>();
				map.put(code, list);
			}
			list.add(action);
		}
		return map;
	}

	public static String getInputName(int inputCode)
	{
		if(inputCode == INPUT_UNBOUND) return "Not Bound";
		if(inputCode == INPUT_L2) return "L2 / LT";
		if(inputCode == INPUT_R2) return "R2 / RT";

		switch(inputCode)
		{
		case KeyEvent.KEYCODE_BUTTON_A:
			return "A / Cross";
		case KeyEvent.KEYCODE_BUTTON_B:
			return "B / Circle";
		case KeyEvent.KEYCODE_BUTTON_X:
			return "X / Square";
		case KeyEvent.KEYCODE_BUTTON_Y:
			return "Y / Triangle";
		case KeyEvent.KEYCODE_BUTTON_L1:
			return "L1 / LB";
		case KeyEvent.KEYCODE_BUTTON_R1:
			return "R1 / RB";
		case KeyEvent.KEYCODE_BUTTON_THUMBL:
			return "L3 (Left Stick Click)";
		case KeyEvent.KEYCODE_BUTTON_THUMBR:
			return "R3 (Right Stick Click)";
		case KeyEvent.KEYCODE_BUTTON_START:
			return "Start / Options";
		case KeyEvent.KEYCODE_BUTTON_SELECT:
			return "Select / Share";
		case KeyEvent.KEYCODE_BUTTON_MODE:
			return "Home / Mode";
		case KeyEvent.KEYCODE_DPAD_UP:
			return "D-Pad Up";
		case KeyEvent.KEYCODE_DPAD_DOWN:
			return "D-Pad Down";
		case KeyEvent.KEYCODE_DPAD_LEFT:
			return "D-Pad Left";
		case KeyEvent.KEYCODE_DPAD_RIGHT:
			return "D-Pad Right";
		case KeyEvent.KEYCODE_DPAD_CENTER:
			return "D-Pad Center";
		default:
		{
			String raw = KeyEvent.keyCodeToString(inputCode);
			if(raw.startsWith("KEYCODE_BUTTON_"))
			{
				return "Button " + raw.substring("KEYCODE_BUTTON_".length());
			}
			if(raw.startsWith("KEYCODE_"))
			{
				return raw.substring("KEYCODE_".length()).replace('_', ' ');
			}
			return "Key " + inputCode;
		}
		}
	}
}
