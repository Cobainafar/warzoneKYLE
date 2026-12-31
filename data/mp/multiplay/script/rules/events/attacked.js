// /////////////////////////////////////////////////////////////////
// WARNING MESSAGES
const BASE_WARNING_INTERVAL = 30000;
const BASE_WARNING_RANGE = 16; // in tiles, attacks further away than this are on another part of the base

// Only warn once in a while about the same part of the base.
function shouldWarnAboutBase(x, y)
{
	baseWarnings = baseWarnings.filter((warning) => (gameTime < warning.time + BASE_WARNING_INTERVAL));
	if (baseWarnings.some((warning) => (distBetweenTwoPoints(warning.x, warning.y, x, y) <= BASE_WARNING_RANGE)))
	{
		return false;
	}
	baseWarnings.push({x: x, y: y, time: gameTime});
	return true;
}

// Base Under Attack
function eventAttacked(victimObj, attackerObj)
{
	if ((victimObj.player === selectedPlayer) && (attackerObj.player !== selectedPlayer) && (gameTime > (lastHitTime + 5000)))
	{
		if (victimObj.type === STRUCTURE)
		{
			if (!shouldWarnAboutBase(victimObj.x, victimObj.y))
			{
				return;
			}
			playSound("pcv337.ogg", victimObj.x, victimObj.y, victimObj.z);	// show position if still alive
		}
		else
		{
			playSound("pcv399.ogg", victimObj.x, victimObj.y, victimObj.z);
		}
		lastHitTime = gameTime;
	}
}
