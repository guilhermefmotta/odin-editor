package com.acme;

public abstract class Animal {
    public abstract String sound();

    public String speak() {
        return name() + ": " + sound();
    }

    protected String name() {
        return "animal";
    }
}
