// /////////////////////////////////////////////////////////////////
// WARNING MESSAGES
const ATTACK_WARNING_INTERVAL = 30000;
const ATTACK_WARNING_RANGE = 16; // in tiles, attacks further away than this are somewhere else

// Only warn once in a while about the same part of the base.
function shouldWarnAboutBase(x, y)
{
	baseWarnings = baseWarnings.filter((warning) => (gameTime < warning.time + ATTACK_WARNING_INTERVAL));
	if (baseWarnings.some((warning) => (distBetweenTwoPoints(warning.x, warning.y, x, y) <= ATTACK_WARNING_RANGE)))
	{
		return false;
	}
	baseWarnings.push({x: x, y: y, time: gameTime});
	return true;
}

// The player already knows about a fight for a while after a warning.
function isKnownFight(x, y)
{
	unitWarnings = unitWarnings.filter((warning) => (gameTime < warning.time + ATTACK_WARNING_INTERVAL));
	const known = unitWarnings.find((warning) => (distBetweenTwoPoints(warning.x, warning.y, x, y) <= ATTACK_WARNING_RANGE));
	if (!known)
	{
		return false;
	}
	// Follow the fight, so that units on the move don't count as being somewhere else.
	known.x = x;
	known.y = y;
	return true;
}

// Base Under Attack
function eventAttacked(victimObj, attackerObj)
{
	if ((victimObj.player !== selectedPlayer) || (attackerObj.player === selectedPlayer))
	{
		return;
	}
	if (victimObj.type !== STRUCTURE && isKnownFight(victimObj.x, victimObj.y))
	{
		return;
	}
	if (gameTime > (lastHitTime + 5000))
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
			unitWarnings.push({x: victimObj.x, y: victimObj.y, time: gameTime});
			playSound("pcv399.ogg", victimObj.x, victimObj.y, victimObj.z);
		}
		lastHitTime = gameTime;
	}
}
