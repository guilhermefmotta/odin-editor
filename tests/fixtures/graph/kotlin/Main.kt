package shop

import kotlin.math.max

interface Priced {
    fun price(): Int
}

class Item(val base: Int) : Priced {
    override fun price(): Int = max(base, discount())
    private fun discount(): Int = 1
}

fun total(items: List<Item>): Int {
    return items.sumOf { it.price() }
}
