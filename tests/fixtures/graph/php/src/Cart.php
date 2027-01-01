<?php
namespace App;

use App\Models\Item;

class Cart extends BaseCart implements Countable
{
    private array $items = [];

    public function add(Item $item): void
    {
        $this->items[] = $item;
        $this->log("add");
    }

    public function count(): int
    {
        return count($this->items);
    }

    private function log(string $m): void
    {
        error_log($m);
    }
}

function make_cart(): Cart
{
    return new Cart();
}
