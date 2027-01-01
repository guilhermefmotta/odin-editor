using System;
using System.Collections.Generic;

namespace Acme.Shop
{
    public interface IRepo
    {
        void Save(Order o);
    }

    public class Order
    {
        public decimal Total() { return Tax(10m); }
        private decimal Tax(decimal v) { return v * 0.2m; }
    }

    public class MemRepo : IRepo
    {
        public void Save(Order o) { Console.WriteLine(o.Total()); }
    }
}
