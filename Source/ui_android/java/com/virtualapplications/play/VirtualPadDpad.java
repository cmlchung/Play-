package com.virtualapplications.play;

import android.graphics.*;

/**
 * Unified 8-way virtual D-pad supporting diagonals (45-degree equal sectors)
 * and smooth thumb sliding across directions, while keeping crisp lift-and-tap
 * responsiveness for double-tap dashing.
 */
class VirtualPadDpad extends VirtualPadItem
{
	private static final float SECTOR_TAN = 0.41421356f; // tan(22.5 deg)
	private static final float CENTER_DEADZONE_RATIO = 0.15f;

	private final RectF _upRect;
	private final RectF _downRect;
	private final RectF _leftRect;
	private final RectF _rightRect;

	private final Bitmap _upBitmap;
	private final Bitmap _downBitmap;
	private final Bitmap _leftBitmap;
	private final Bitmap _rightBitmap;

	private boolean _upPressed = false;
	private boolean _downPressed = false;
	private boolean _leftPressed = false;
	private boolean _rightPressed = false;

	public VirtualPadDpad(
			RectF upRect, Bitmap upBitmap,
			RectF downRect, Bitmap downBitmap,
			RectF leftRect, Bitmap leftBitmap,
			RectF rightRect, Bitmap rightBitmap)
	{
		super(computeUnionBounds(upRect, downRect, leftRect, rightRect));
		_upRect = upRect;
		_downRect = downRect;
		_leftRect = leftRect;
		_rightRect = rightRect;
		_upBitmap = upBitmap;
		_downBitmap = downBitmap;
		_leftBitmap = leftBitmap;
		_rightBitmap = rightBitmap;
	}

	private static RectF computeUnionBounds(RectF a, RectF b, RectF c, RectF d)
	{
		RectF r = new RectF(a);
		r.union(b);
		r.union(c);
		r.union(d);
		return r;
	}

	private void setDirections(boolean up, boolean down, boolean left, boolean right)
	{
		if(up != _upPressed)
		{
			_upPressed = up;
			InputManager.setButtonState(InputManagerConstants.BUTTON_UP, up);
		}
		if(down != _downPressed)
		{
			_downPressed = down;
			InputManager.setButtonState(InputManagerConstants.BUTTON_DOWN, down);
		}
		if(left != _leftPressed)
		{
			_leftPressed = left;
			InputManager.setButtonState(InputManagerConstants.BUTTON_LEFT, left);
		}
		if(right != _rightPressed)
		{
			_rightPressed = right;
			InputManager.setButtonState(InputManagerConstants.BUTTON_RIGHT, right);
		}
	}

	private void updateFromPoint(float x, float y)
	{
		float dx = x - _bounds.centerX();
		float dy = y - _bounds.centerY();
		float halfSize = Math.min(_bounds.width(), _bounds.height()) * 0.5f;
		float deadzone = halfSize * CENTER_DEADZONE_RATIO;

		if((dx * dx + dy * dy) < (deadzone * deadzone))
		{
			setDirections(false, false, false, false);
			return;
		}

		float ax = Math.abs(dx);
		float ay = Math.abs(dy);

		boolean left = (ax > ay * SECTOR_TAN) && (dx < 0.0f);
		boolean right = (ax > ay * SECTOR_TAN) && (dx > 0.0f);
		boolean up = (ay > ax * SECTOR_TAN) && (dy < 0.0f);
		boolean down = (ay > ax * SECTOR_TAN) && (dy > 0.0f);

		setDirections(up, down, left, right);
	}

	@Override
	public void onPointerDown(float x, float y)
	{
		updateFromPoint(x, y);
		super.onPointerDown(x, y);
	}

	@Override
	public void onPointerMove(float x, float y)
	{
		updateFromPoint(x, y);
		super.onPointerMove(x, y);
	}

	@Override
	public void onPointerUp()
	{
		setDirections(false, false, false, false);
		super.onPointerUp();
	}

	private void drawArrow(Canvas canvas, RectF rect, Bitmap bitmap, boolean pressed)
	{
		Paint paint = new Paint();
		paint.setAntiAlias(true);
		paint.setFilterBitmap(true);
		if(pressed)
		{
			paint.setColorFilter(new LightingColorFilter(0xFFBBBBBB, 0x00000000));
		}
		canvas.drawBitmap(bitmap, null, rect, paint);
	}

	@Override
	public void draw(Canvas canvas)
	{
		drawArrow(canvas, _upRect, _upBitmap, _upPressed);
		drawArrow(canvas, _downRect, _downBitmap, _downPressed);
		drawArrow(canvas, _leftRect, _leftBitmap, _leftPressed);
		drawArrow(canvas, _rightRect, _rightBitmap, _rightPressed);
	}
}
